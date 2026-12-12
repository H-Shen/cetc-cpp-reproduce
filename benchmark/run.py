#!/usr/bin/env python3
"""Validate and benchmark the mcpp-built tc and fuzz binaries.

Invoked inside the pinned container by scripts/task.py (via ./scripts/cetc.sh). The runner never
compiles: it takes the exact binaries mcpp produced (--binary, --fuzz-binary) and the build
record task.py wrote (--build-info). Expected triangle counts come only from the independent
Python bitset reference below, never from the C++ registry or kernels.
"""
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
SCHEMA_VERSION = 2
# Inputs whose hashes describe a run, as paths relative to the checkout.
SOURCE_GLOBS = ("mcpp.toml", "mcpp.lock", "Dockerfile", ".dockerignore", "src/*", "tests/*.cpp",
                "tests/*.py", "tests/probes/*/mcpp.toml", "tests/probes/*/src/*",
                "benchmark/run.py", "scripts/*")
KERNELS = ("fh", "cetc-seq", "cetc-seq-fe", "cetc-seq-s", "cetc-seq-sr", "cetc-sm")
ROW = re.compile(r"^(\S+)\s+(Alg \d+|-)\s+(yes|no)\s+(\d+)\s+([0-9.]+)\s*$")
CSV_FIELDS = "graph n m expected_triangles requested_threads repetitions algorithm parallel triangles seconds".split()

# The reproduction's public algorithm table (ID, paper label, parallel), kept here
# independently of the C++ registry so the runner checks the binary rather than trusting it.
CANONICAL = (
    ("triples", "Alg 1", False), ("ir", "Alg 2", False), ("vertex", "Alg 3", False),
    ("w", "-", False), ("wd", "-", False), ("em", "Alg 4", False), ("emd", "-", False),
    ("eb", "-", False), ("ebd", "-", False), ("et", "-", False), ("etd", "-", False),
    ("eh", "-", False), ("ehd", "-", False), ("f", "Alg 5", False), ("fh", "Alg 6", False),
    ("fhd", "-", False), ("ts", "-", False), ("la", "-", False), ("cetc-seq", "Alg 10", False),
    ("cetc-seq-d", "-", False), ("cetc-seq-fe", "Alg 11", False), ("cetc-seq-s", "Alg 12", False),
    ("cetc-seq-sd", "-", False), ("cetc-seq-sr", "Alg 13", False), ("wp", "-", True),
    ("wdp", "-", True), ("emp", "Alg 7", True), ("emdp", "-", True), ("ebp", "Alg 8", True),
    ("ebdp", "-", True), ("etp", "-", True), ("etdp", "-", True), ("ehp", "Alg 9", True),
    ("ehdp", "-", True), ("cetc-sm", "Alg 14", True),
)
ALL_IDS = tuple(name for name, _, _ in CANONICAL)
DEFAULT_IDS = tuple(name for name in ALL_IDS if name != "triples")

# SHA-256 of every generated input at seed 0, recorded from the unmodified baseline
# (commit 9aa18d7, GCC 15) and equal to benchmark/results/macos-x86_64/results.json.
BASELINE_GRAPH_SHA256 = {
    "empty": "282d0253d41a35685983c4ec0d0ff3b8497fdc9b3956a6e4a2c34cbce982e08a",
    "star": "cf13cebaddfa393ead43114fc8fbcf3815a42fbb2245d242abafd49f0d66603c",
    "K3": "d2f949275646baa11ccd27f490050f813842dfd1955c33b49cc7493cf8b3841b",
    "K4": "7709e98280499819b601e9fa598b1ec1ace045d7bbcbea750b588c15ac684afb",
    "C5": "11fdfc35bbda3ccf0a80b333080a8c9bbaa63be49cc4848a74c7aaa9bb51f8d0",
    "K3_4": "416b8d998ee7a7a8d2a4933270324a20107a7d7ce1f716a82abee7baa607da93",
    "two_triangles_isolates": "06fa7a94e3bddbb064f2fde757f6312778a28fdf3e02cd352823e9a6ccaddee6",
    "random0": "0b1354efd157dc65d27b638704c61b59572fec1eae8b33624cba58bcc2bdadc1",
    "random1": "03d3d90e041c7b76a8fc94b947f7c9fb620b650d5ee540170c41e9f04df7f61e",
    "random2": "55d21f8e10855cfdafdb75f421173f052e22241f1c12f6b7844d31b2fae08548",
    "rmat6": "f37d1c1d747b7b388045c8290263187f3f612f5565e3e40f9da73c0938addcc4",
    "rmat8": "214595c87ea7b755b18125f09a269dc2bd4d95ca737e20eba24c1e8aa661cc1e",
    "rmat10": "af673c150659e4177397075d5ed79d77488aca2c3cdc071a789744d6ffaf8d1d",
}
# Paper Table 1 counts for the default scales at seed 0.
PAPER_TRIANGLES = {6: 9100, 8: 39602, 10: 187855}
# Directories that hold historical evidence and are never written.
PROTECTED_OUTPUTS = (ROOT / "benchmark" / "results" / "macos-x86_64",)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read_text(path, default=None):
    try:
        return Path(path).read_text().strip()
    except OSError:
        return default


def source_hashes():
    """Hashes of the run's inputs, keyed by path relative to the checkout."""
    files = sorted({p for pattern in SOURCE_GLOBS for p in ROOT.glob(pattern) if p.is_file()})
    return {p.relative_to(ROOT).as_posix(): sha256(p) for p in files}


def manifest_hash(hashes):
    text = "".join(f"{digest}  {path}\n" for path, digest in sorted(hashes.items()))
    return hashlib.sha256(text.encode()).hexdigest()


def cpu_info():
    model, flags, hypervisor = None, [], None
    for line in (read_text("/proc/cpuinfo", "") or "").splitlines():
        key, _, value = line.partition(":")
        key, value = key.strip(), value.strip()
        if key == "model name" and model is None:
            model = value
        elif key == "flags" and not flags:
            flags = value.split()
    if flags:
        hypervisor = "hypervisor" in flags
    return model, flags, hypervisor


def environment():
    """What the run could observe about its machine; unknown values stay None."""
    model, flags, hypervisor = cpu_info()
    os_release = {}
    for line in (read_text("/etc/os-release", "") or "").splitlines():
        key, _, value = line.partition("=")
        if key in ("ID", "VERSION_ID", "PRETTY_NAME"):
            os_release[key] = value.strip('"')
    try:
        affinity = len(os.sched_getaffinity(0))
    except (AttributeError, OSError):
        affinity = None
    host_arch = os.environ.get("CETC_HOST_ARCH")
    if hypervisor:
        execution = "virtualized (CPUID hypervisor flag set)"
    elif host_arch and host_arch not in (platform.machine(), {"x86_64": "amd64"}.get(platform.machine())):
        execution = f"emulated ({platform.machine()} on {host_arch} host)"
    elif hypervisor is False:
        execution = "no hypervisor flag observed (native or undetected virtualization)"
    else:
        execution = "unknown"
    return {
        "os_release": os_release, "kernel": platform.release(), "machine": platform.machine(),
        "cpu_model": model, "cpu_flags": flags, "execution": execution,
        "logical_cpus": os.cpu_count(), "affinity_cpus": affinity,
        "cgroup_cpu_max": read_text("/sys/fs/cgroup/cpu.max"),
        "cgroup_cpuset": read_text("/sys/fs/cgroup/cpuset.cpus.effective"),
        "cgroup_memory_max": read_text("/sys/fs/cgroup/memory.max"),
        "container_image_id": os.environ.get("CETC_IMAGE_ID"),
        "container_image": os.environ.get("CETC_IMAGE"),
        "container_base_image": os.environ.get("CETC_BASE_IMAGE"),
        "host_docker_arch": host_arch,
    }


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
        self.args, self.work = args, work
        self.binary, self.fuzz_binary = args.binary, args.fuzz_binary
        build = json.loads(args.build_info.read_text()) if args.build_info else {}
        tc_unit = build.get("compile", {}).get("src/main.cpp", {})
        hashes = source_hashes()
        self.result = {
            "schema_version": SCHEMA_VERSION, "mode": args.mode,
            "status": "running", "platform": platform.platform(), "machine": platform.machine(),
            "logical_cpus": os.cpu_count(), "python": platform.python_version(),
            "github_sha": os.environ.get("GITHUB_SHA"),
            "compiler_command": tc_unit.get("compiler"), "flags": tc_unit.get("flags"),
            "cppflags": None, "ldflags": build.get("link", {}).get("tc"), "ldlibs": None,
            "source_sha256": hashes,
            "runner_sha256": sha256(Path(__file__)),
            "seed": args.seed, "scales": args.scales, "threads": args.threads,
            "repetitions": args.loops, "graph_sha256": {}, "checks": [], "benchmarks": [],
            "provenance": {
                "git_commit": os.environ.get("CETC_GIT_COMMIT"),
                "git_tree": os.environ.get("CETC_GIT_TREE"),
                "git_dirty": {"0": False, "1": True}.get(os.environ.get("CETC_GIT_DIRTY", "")),
                "source_manifest_sha256": manifest_hash(hashes),
                "binaries": {"tc": sha256(self.binary), "fuzz": sha256(self.fuzz_binary)},
                "build": build,
            },
            "environment": environment(),
            "methodology": {
                "timer": "std::chrono::steady_clock around each kernel call in tc",
                "reported": "mean seconds over the repetitions, printed with six decimals",
                "includes": "algorithm-specific allocation and BFS preprocessing",
                "excludes": "loading, validation and reference counting",
                "warmup": None, "pinning": None, "OMP_DYNAMIC": "FALSE",
                "subprocess_timeout_seconds": args.timeout,
            },
            "notes": [
                "RMAT ports the authors' create_graph_RMAT with glibc rand(); seed 0 rebuilds the paper's Table 1 instances.",
                "Function means include BFS and allocations; exclude loading, validation, and reference counting.",
                "No separate warmup or CPU pinning; small-scale timings are illustrative.",
                "Docker Linux measurements; not comparable with the historical native macOS results in benchmark/results/macos-x86_64.",
            ],
        }
        if build.get("compiler_version"):
            self.result["compiler"] = build["compiler_version"]

    def command(self, command, name):
        log = self.work / "logs" / name
        log.parent.mkdir(exist_ok=True)
        try:
            run = subprocess.run(command, text=True, capture_output=True,
                                 timeout=self.args.timeout,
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
        digest = sha256(path)
        self.result["graph_sha256"][name] = digest
        if self.args.seed == 0 and name in BASELINE_GRAPH_SHA256:
            require(digest == BASELINE_GRAPH_SHA256[name],
                    f"{name}: graph SHA-256 {digest} differs from the baseline")
        return path

    def measure(self, path, threads, loops, expected, algorithm=None, triples=True):
        command = [str(self.binary), "-f", str(path), "-t", str(threads), "-l", str(loops)]
        if algorithm:
            command += ["-a", algorithm]
        elif triples:
            command += ["--triples"]
        text = self.command(command, f"{path.stem}-t{threads}-{algorithm or 'all'}.txt")
        rows, labels = [], []
        for line in text.splitlines():
            if match := ROW.match(line):
                name, label, parallel, count, seconds = match.groups()
                labels.append(label)
                rows.append({"algorithm": name, "parallel": parallel == "yes",
                             "triangles": int(count), "seconds": float(seconds)})
        wanted = (algorithm,) if algorithm else ALL_IDS if triples else DEFAULT_IDS
        got = tuple(r["algorithm"] for r in rows)
        require(got == wanted, f"{path.stem}: algorithm rows {got} differ from the canonical {wanted}")
        table = {name: (label, parallel) for name, label, parallel in CANONICAL}
        for row, label in zip(rows, labels):
            require(table[row["algorithm"]] == (label, row["parallel"]),
                    f"{path.stem}: {row['algorithm']} reports label {label!r}, parallel "
                    f"{row['parallel']}; expected {table[row['algorithm']]}")
        require(all(r["triangles"] == expected for r in rows),
                f"{path.stem}: count differs from independent reference {expected}")
        return rows

    def execute(self):
        args = self.args
        text = self.command([str(self.fuzz_binary)], "fuzz.txt")
        self.result["fuzz"] = "passed"
        if match := re.search(r"observed OpenMP threads: (\d+)", text):
            self.result["observed_openmp_threads_fuzz"] = int(match.group(1))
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
            if args.seed == 0 and scale in PAPER_TRIANGLES:
                require(expected == PAPER_TRIANGLES[scale],
                        f"{name}: reference count {expected} differs from the paper's "
                        f"{PAPER_TRIANGLES[scale]}")
            rows = self.measure(path, args.threads, 1, expected, triples=False)
            self.result["checks"].append({
                "graph": name, "n": n, "m": len(edges), "threads": args.threads,
                "algorithms": len(rows), "repetitions": 1,
                "expected_triangles": expected, "pass": True,
            })
            if args.mode == "check":
                print(f"PASS {name}: {expected} triangles; 34 algorithms", flush=True)
                continue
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
            for path in self.args.evidence:
                if path.is_file():
                    archive.write(path, f"build/{path.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True, help="mcpp-built tc")
    parser.add_argument("--fuzz-binary", type=Path, required=True, help="mcpp-built fuzz")
    parser.add_argument("--build-info", type=Path, help="build record written by scripts/task.py")
    parser.add_argument("--evidence", type=Path, nargs="*", default=[],
                        help="extra files (build logs) to add to evidence.zip")
    parser.add_argument("--mode", choices=("full", "check"), default="full",
                        help="check validates every graph but skips the six timed kernels")
    parser.add_argument("--timeout", type=positive, default=120,
                        help="seconds per tc/fuzz invocation (default 120)")
    parser.add_argument("--threads", type=positive, required=True)
    parser.add_argument("--loops", type=positive, required=True)
    parser.add_argument("--seed", type=int, choices=range(RAND_MAX + 1), metavar="0..2147483647",
                        required=True)
    parser.add_argument("--scales", type=positive, nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if any(scale < 6 for scale in args.scales):
        parser.error("RMAT scales must be >= 6 for edge factor 16")
    for flag, path in (("--binary", args.binary), ("--fuzz-binary", args.fuzz_binary)):
        if not path.is_file() or not os.access(path, os.X_OK):
            parser.error(f"{flag} {path} is not an executable file")
    args.binary, args.fuzz_binary = args.binary.resolve(), args.fuzz_binary.resolve()
    args.output = args.output.resolve()
    for protected in PROTECTED_OUTPUTS:
        if args.output == protected or protected in args.output.parents:
            parser.error(f"{args.output} holds historical evidence and is never written")
    # A fresh directory per run: results are never merged with or mistaken for an earlier run.
    if args.output.exists() and any(args.output.iterdir()):
        parser.error(f"{args.output} is not empty; choose a new output directory")
    args.output.mkdir(parents=True, exist_ok=True)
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
