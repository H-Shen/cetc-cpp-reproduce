#!/usr/bin/env python3
"""Validate and benchmark main.cpp and fuzz.cpp; invoke through make benchmark."""
import argparse
import csv
from datetime import datetime, timezone
import hashlib
import itertools
import json
import os
from pathlib import Path
import platform
import random
import re
import shlex
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "main.cpp"
FUZZ = ROOT / "fuzz.cpp"
SOURCES = (SOURCE, FUZZ, ROOT / "graph.hpp", ROOT / "io.hpp", ROOT / "algorithms.hpp")
KERNELS = ("fh", "cetc-seq", "cetc-seq-fe", "cetc-seq-s", "cetc-seq-sr", "cetc-sm")
ROW = re.compile(r"^(\S+)\s+(?:Alg \d+|-)\s+(yes|no)\s+(\d+)\s+([0-9.]+)\s*$")
CSV_FIELDS = "graph n m expected_triangles requested_threads repetitions algorithm parallel triangles seconds".split()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def positive(text):
    value = int(text)
    if value < 1:
        raise argparse.ArgumentTypeError("must be positive")
    return value


def count_triangles(n, edges):
    """Independent bitset reference: count each u < v < w once."""
    masks = [0] * n
    for u, v in edges:
        masks[u] |= 1 << v
        masks[v] |= 1 << u
    return sum(((masks[u] & masks[v]) >> (v + 1)).bit_count() for u, v in edges)


def fixtures():
    graphs = [
        ("empty", 5, set()),
        ("star", 9, {(0, i) for i in range(1, 9)}),
        ("K3", 3, set(itertools.combinations(range(3), 2))),
        ("K4", 4, set(itertools.combinations(range(4), 2))),
        ("C5", 5, {(0, 1), (1, 2), (2, 3), (3, 4), (0, 4)}),
        ("K3_4", 7, {(u, v) for u in range(3) for v in range(3, 7)}),
        ("two_triangles_isolates", 8, {(0, 1), (0, 2), (1, 2), (3, 4), (3, 5), (4, 5)}),
    ]
    for seed, density in enumerate((0.15, 0.45, 0.8)):
        rng = random.Random(seed)
        edges = {e for e in itertools.combinations(range(18), 2) if rng.random() < density}
        graphs.append((f"random{seed}", 18, edges))
    return graphs


RAND_MAX = 2147483647


def glibc_rand(seed):
    """glibc rand() after srand(seed); srand(0) acts as the default seed 1."""
    r = [seed or 1]
    for _ in range(30):
        r.append(16807 * r[-1] % RAND_MAX)
    r += r[:3]
    for i in range(34, 344):
        r.append((r[i - 31] + r[i - 3]) & 0xFFFFFFFF)
    r = r[-34:]
    while True:
        value = (r[-31] + r[-3]) & 0xFFFFFFFF
        r.append(value)
        del r[0]
        yield value >> 1


def rmat(scale, seed):
    """Port of the authors' create_graph_RMAT (graph.c): 16n unique edges, no self-loops."""
    rand, n, edges = glibc_rand(seed), 1 << scale, set()
    a, b, c = 0.57, 0.19, 0.19
    while len(edges) < 16 * n:
        src = dst = 0
        for level in range(scale):
            r = next(rand) / RAND_MAX
            if r < a:
                continue
            if r < a + b:
                dst |= 1 << level
            elif r < a + b + c:
                src |= 1 << level
            else:
                src |= 1 << level
                dst |= 1 << level
        if src != dst:
            edges.add((min(src, dst), max(src, dst)))
    return n, edges


class Benchmark:
    def __init__(self, args, work):
        self.args, self.work, self.binary = args, work, work / "tc"
        self.build = {key: shlex.split(os.environ.get(key, ""))
                      for key in ("CXX", "CPPFLAGS", "CXXFLAGS", "LDFLAGS", "LDLIBS")}
        self.result = {
            "status": "running", "platform": platform.platform(), "machine": platform.machine(),
            "logical_cpus": os.cpu_count(), "python": platform.python_version(),
            "github_sha": os.environ.get("GITHUB_SHA"), "compiler_command": self.build["CXX"],
            "flags": self.build["CXXFLAGS"], "cppflags": self.build["CPPFLAGS"],
            "ldflags": self.build["LDFLAGS"], "ldlibs": self.build["LDLIBS"],
            "source_sha256": {
                path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in SOURCES
            },
            "runner_sha256": hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
            "seed": args.seed, "scales": args.scales, "threads": args.threads,
            "repetitions": args.loops, "graph_sha256": {}, "checks": [], "benchmarks": [],
            "notes": [
                "RMAT ports the authors' create_graph_RMAT with glibc rand(); seed 0 rebuilds the paper's Table 1 instances.",
                "Function means include BFS and allocations; exclude loading, validation, and reference counting.",
                "No separate warmup or CPU pinning; small-scale timings are illustrative.",
            ],
        }

    def command(self, command, name):
        log = self.work / "logs" / name
        log.parent.mkdir(exist_ok=True)
        try:
            run = subprocess.run(command, text=True, capture_output=True, timeout=120,
                                 env=dict(os.environ, OMP_DYNAMIC="FALSE"))
        except subprocess.TimeoutExpired as error:
            log.write_text(f"{shlex.join(command)}\n{error}\n{error.stdout!r}\n{error.stderr!r}\n")
            raise RuntimeError(f"{name}: timed out; see evidence.zip") from error
        log.write_text(shlex.join(command) + "\n" + run.stdout + run.stderr)
        require(run.returncode == 0, f"{name}: command failed; see evidence.zip\n{run.stderr}")
        return run.stdout

    def graph(self, name, n, edges):
        path = self.work / "graphs" / f"{name}.mtx"
        path.parent.mkdir(exist_ok=True)
        with path.open("w") as out:
            out.write(f"%%MatrixMarket matrix coordinate pattern symmetric\n{n} {n} {len(edges)}\n")
            for u, v in sorted(edges):
                out.write(f"{u+1} {v+1}\n")
        self.result["graph_sha256"][name] = hashlib.sha256(path.read_bytes()).hexdigest()
        return path

    def measure(self, path, threads, loops, expected, algorithm=None, triples=True):
        command = [str(self.binary), "-f", str(path), "-t", str(threads), "-l", str(loops)]
        if algorithm:
            command += ["-a", algorithm]
        elif triples:
            command += ["--triples"]
        text = self.command(command, f"{path.stem}-t{threads}-{algorithm or 'all'}.txt")
        rows = []
        for line in text.splitlines():
            if match := ROW.match(line):
                name, parallel, count, seconds = match.groups()
                rows.append({"algorithm": name, "parallel": parallel == "yes",
                             "triangles": int(count), "seconds": float(seconds)})
        wanted = 1 if algorithm else 35 if triples else 34
        require(len(rows) == wanted and len({r["algorithm"] for r in rows}) == wanted,
                f"{path.stem}: missing or duplicate algorithm results")
        require(not algorithm or rows[0]["algorithm"] == algorithm, "Unexpected algorithm")
        require(all(r["triangles"] == expected for r in rows),
                f"{path.stem}: count differs from independent reference {expected}")
        return rows

    def compile(self, source, binary, name):
        b = self.build
        self.command([*b["CXX"], *b["CPPFLAGS"], *b["CXXFLAGS"], str(source),
                      *b["LDFLAGS"], *b["LDLIBS"], "-o", str(binary)], name)

    def execute(self):
        args = self.args
        self.result["compiler"] = self.command([*self.build["CXX"], "--version"],
                                               "compiler.txt").splitlines()[0]
        self.compile(SOURCE, self.binary, "compile.txt")
        self.compile(FUZZ, self.work / "fuzz", "compile-fuzz.txt")
        self.command([str(self.work / "fuzz")], "fuzz.txt")
        self.result["fuzz"] = "passed"
        print("PASS fuzz: random graphs and large FE/SR branches", flush=True)
        for name, n, edges in fixtures():
            path, expected = self.graph(name, n, edges), count_triangles(n, edges)
            for threads in sorted({1, args.threads}):
                rows = self.measure(path, threads, 2, expected)
                self.result["checks"].append({
                    "graph": name, "n": n, "m": len(edges), "threads": threads,
                    "algorithms": len(rows), "repetitions": 2,
                    "expected_triangles": expected, "pass": True,
                })
            print(f"PASS {name}: {expected} triangles; all 35 algorithms", flush=True)
        for scale in args.scales:
            n, edges = rmat(scale, args.seed)
            name, expected = f"rmat{scale}", count_triangles(n, edges)
            path = self.graph(name, n, edges)
            rows = self.measure(path, args.threads, 1, expected, triples=False)
            self.result["checks"].append({
                "graph": name, "n": n, "m": len(edges), "threads": args.threads,
                "algorithms": len(rows), "repetitions": 1,
                "expected_triangles": expected, "pass": True,
            })
            for algorithm in KERNELS:
                row = self.measure(path, args.threads, args.loops, expected, algorithm)[0]
                self.result["benchmarks"].append({
                    "graph": name, "n": n, "m": len(edges), "expected_triangles": expected,
                    "requested_threads": args.threads, "repetitions": args.loops, **row,
                })
            print(f"PASS {name}: {expected} triangles; 34 algorithms, six timed", flush=True)

    def save(self):
        self.result["finished_utc"] = datetime.now(timezone.utc).isoformat()
        (self.args.output / "results.json").write_text(json.dumps(self.result, indent=2) + "\n")
        with (self.args.output / "timings.csv").open("w", newline="") as out:
            writer = csv.DictWriter(out, fieldnames=CSV_FIELDS)
            writer.writeheader()
            writer.writerows(self.result["benchmarks"])
        with zipfile.ZipFile(self.args.output / "evidence.zip", "w", zipfile.ZIP_DEFLATED) as archive:
            for path in sorted(self.work.glob("*/*")):
                archive.write(path, path.relative_to(self.work))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--threads", type=positive, required=True)
    parser.add_argument("--loops", type=positive, required=True)
    parser.add_argument("--seed", type=int, choices=range(RAND_MAX + 1), metavar="0..2147483647",
                        required=True)
    parser.add_argument("--scales", type=positive, nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if any(scale < 6 for scale in args.scales):
        parser.error("RMAT scales must be >= 6 for edge factor 16")
    if not os.environ.get("CXX") or not os.environ.get("CXXFLAGS"):
        parser.error("use make benchmark to supply the compiler and flags")
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    for name in ("results.json", "timings.csv", "evidence.zip"):
        (args.output / name).unlink(missing_ok=True)
    with tempfile.TemporaryDirectory(prefix="cetc-benchmark-") as temporary:
        benchmark = Benchmark(args, Path(temporary))
        try:
            benchmark.execute()
            benchmark.result["status"] = "passed"
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            benchmark.result.update(status="failed", error=str(error))
            print(f"ERROR: {error}", file=sys.stderr)
        finally:
            benchmark.save()
        print(f"Results: {args.output}", flush=True)
        return 0 if benchmark.result["status"] == "passed" else 1


if __name__ == "__main__":
    sys.exit(main())
