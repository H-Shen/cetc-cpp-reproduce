#!/usr/bin/env python3
"""Targeted CLI and input regressions for tc (edge graphs, malformed input, arguments, threads).

Expected counts come from an independent brute-force reference in this file. Runs inside the
pinned container through scripts/task.py; standard library only.
"""
import argparse
import itertools
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROW = re.compile(r"^(\S+)\s+(Alg \d+|-)\s+(yes|no)\s+(\d+)\s+([0-9.]+)\s*$")
THREADS = re.compile(r"^threads:\s+(\d+)\s*$", re.M)
ALL = 35
DEFAULT = 34


def triangles(n, entries):
    """Brute-force count on the normalized graph: undirected, deduplicated, no self-loops."""
    edges = {(min(u, v), max(u, v)) for u, v in entries if u != v}
    return sum(1 for a, b, c in itertools.combinations(range(n), 3)
               if (a, b) in edges and (b, c) in edges and (a, c) in edges)


def mtx(n, entries, field="pattern", banner=True):
    head = f"%%MatrixMarket matrix coordinate {field} general\n" if banner else ""
    values = {"pattern": "", "real": " 1.5", "integer": " 3", "complex": " 1 2"}[field]
    body = "".join(f"{u + 1} {v + 1}{values}\n" for u, v in entries)
    return f"{head}{n} {n} {len(entries)}\n{body}"


# name, file text (None: no -f file), arguments, expected status, stderr fragment or count
CASES = []


def valid(name, n, entries, *, args=(), rows=DEFAULT, **kw):
    CASES.append({"name": name, "text": mtx(n, entries, **kw), "args": list(args), "status": 0,
                  "expected": triangles(n, entries), "rows": rows})


def invalid(name, text, fragment, args=()):
    CASES.append({"name": name, "text": text, "args": list(args), "status": 1,
                  "stderr": fragment})


K4 = list(itertools.combinations(range(4), 2))
valid("zero-vertex graph", 0, [], args=["--triples"], rows=ALL)
valid("vertices without edges", 7, [], args=["--triples"], rows=ALL)
valid("disconnected K4 and K3 with isolates", 12,
      K4 + [(5, 6), (6, 7), (5, 7)], args=["--triples"], rows=ALL)
valid("duplicates, reversed duplicates and self-loops", 5,
      [(0, 1), (1, 0), (0, 1), (1, 2), (2, 0), (3, 3), (4, 4), (2, 3)], args=["--triples"], rows=ALL)
valid("headerless size line", 4, K4, banner=False)
valid("real field", 4, K4, field="real")
valid("integer field", 4, K4, field="integer")
valid("complex field", 4, K4, field="complex")
valid("single algorithm", 4, K4, args=["-a", "cetc-seq-sr"], rows=1)
valid("triples only on request", 4, K4, args=["-a", "triples"], rows=1)
for threads in (1, 2, 4):
    valid(f"all algorithms with {threads} thread(s)", 10,
          [(u, v) for u, v in itertools.combinations(range(10), 2) if (u * 7 + v * 3) % 5 < 3],
          args=["--triples", "-t", str(threads), "-l", "2"], rows=ALL)

invalid("missing file", None, "cannot open", args=["-f", "/nonexistent/graph.mtx"])
invalid("empty file", "", "is empty")
invalid("array format", "%%MatrixMarket matrix array real general\n2 2\n1\n2\n3\n4\n",
        "only 'coordinate' format")
invalid("unsupported field", "%%MatrixMarket matrix coordinate hermitian general\n2 2 1\n1 2 1\n",
        "unsupported Matrix Market field")
invalid("no size line", "%%MatrixMarket matrix coordinate pattern general\n% comment\n",
        "has no size line")
invalid("size line with two fields", "%%MatrixMarket matrix coordinate pattern general\n3 3\n",
        "size line has 2 fields")
invalid("negative dimension", "%%MatrixMarket matrix coordinate pattern general\n-3 -3 0\n",
        "not a non-negative integer")
invalid("non-square", "%%MatrixMarket matrix coordinate pattern general\n3 4 0\n", "not square")
invalid("vertex count beyond 32 bits",
        "%%MatrixMarket matrix coordinate pattern general\n4294967296 4294967296 0\n",
        "exceeds the 32-bit vertex id limit")
invalid("size beyond 64 bits",
        "%%MatrixMarket matrix coordinate pattern general\n3 3 18446744073709551616\n",
        "not a non-negative integer")
invalid("more entries than declared",
        "%%MatrixMarket matrix coordinate pattern general\n3 3 1\n1 2\n2 3\n", "has more data")
invalid("fewer entries than declared",
        "%%MatrixMarket matrix coordinate pattern general\n3 3 3\n1 2\n", "ends after 1")
invalid("index zero", "%%MatrixMarket matrix coordinate pattern general\n3 3 1\n0 1\n",
        "out of range")
invalid("index above n", "%%MatrixMarket matrix coordinate pattern general\n3 3 1\n1 4\n",
        "out of range")
invalid("index beyond 32 bits",
        "%%MatrixMarket matrix coordinate pattern general\n3 3 1\n1 4294967297\n",
        "non-integer index")
invalid("non-integer index", "%%MatrixMarket matrix coordinate pattern general\n3 3 1\n1 2.0\n",
        "non-integer index")
invalid("missing value for real field",
        "%%MatrixMarket matrix coordinate real general\n3 3 1\n1 2\n", "has 2 fields, expected 3")
invalid("extra token for pattern field",
        "%%MatrixMarket matrix coordinate pattern general\n3 3 1\n1 2 9\n",
        "has 3 fields, expected 2")
invalid("no -f", None, "no input graph (-f)")
invalid("unknown argument", None, "unknown argument '--bogus'", args=["--bogus"])
invalid("unknown algorithm", mtx(4, K4), "unknown algorithm 'nope'", args=["-a", "nope"])
invalid("-l zero", mtx(4, K4), "-l needs a positive integer, got '0'", args=["-l", "0"])
invalid("-l partial number", mtx(4, K4), "-l needs a positive integer, got '5x'", args=["-l", "5x"])
invalid("-t negative", mtx(4, K4), "-t needs a positive integer, got '-1'", args=["-t", "-1"])
invalid("-t overflow", mtx(4, K4), "-t needs a positive integer, got '99999999999'",
        args=["-t", "99999999999"])
invalid("-a without value", None, "-a needs an argument", args=["-a"])


def run_case(binary, case, work, timeout):
    args = list(case["args"])
    if case["text"] is not None:
        path = work / (re.sub(r"\W+", "_", case["name"]) + ".mtx")
        path.write_text(case["text"])
        args = ["-f", str(path), *args]
    run = subprocess.run([str(binary), *args], capture_output=True, text=True, timeout=timeout,
                         env=dict(os.environ, OMP_DYNAMIC="FALSE"))
    problems = []
    if run.returncode != case["status"]:
        problems.append(f"status {run.returncode}, expected {case['status']}")
    if case["status"] == 0:
        rows = [ROW.match(line) for line in run.stdout.splitlines()]
        rows = [m for m in rows if m]
        if len(rows) != case["rows"]:
            problems.append(f"{len(rows)} result rows, expected {case['rows']}")
        wrong = [m.group(1) for m in rows if int(m.group(4)) != case["expected"]]
        if wrong:
            problems.append(f"count differs from {case['expected']} for {wrong}")
        if "-t" in case["args"]:
            wanted = int(case["args"][case["args"].index("-t") + 1])
            seen = THREADS.search(run.stdout)
            if not seen or int(seen.group(1)) != wanted:
                problems.append(f"threads line {seen and seen.group(1)}, expected {wanted}")
    elif case["stderr"] not in run.stderr:
        problems.append(f"stderr lacks {case['stderr']!r}")
    if "Sanitizer" in run.stderr or "runtime error:" in run.stderr:
        problems.append("sanitizer report")
    return {"name": case["name"], "args": case["args"], "status": run.returncode,
            "pass": not problems, "problems": problems,
            "stdout": run.stdout[-4000:], "stderr": run.stderr[-4000:]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="JSON report to write")
    parser.add_argument("--timeout", type=int, default=120)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="cetc-regress-") as temporary:
        results = [run_case(args.binary, case, Path(temporary), args.timeout) for case in CASES]
    for r in results:
        print(f"{'PASS' if r['pass'] else 'FAIL'} {r['name']}" +
              ("" if r["pass"] else f": {'; '.join(r['problems'])}"), flush=True)
    failed = sum(not r["pass"] for r in results)
    args.output.write_text(json.dumps({"cases": len(results), "failed": failed,
                                       "results": results}, indent=2) + "\n")
    print(f"{len(results) - failed}/{len(results)} regression cases passed", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
