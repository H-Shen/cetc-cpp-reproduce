#!/usr/bin/env python3
"""In-container driver for ./scripts/cetc.sh. Do not run on the host.

The checkout is mounted read-only at /src; the selected inputs are copied to a disposable
work tree on the container's tmpfs, built there with mcpp (offline), and only /out is
writable. Every build is fresh, so a command never runs a stale binary. Standard library only.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import socket
import subprocess
import sys
import time

SRC = Path("/src")
OUT = Path("/out")
WORK = Path("/tmp/work")
# The inputs a build or run reads; nothing else of the checkout enters the work tree.
INPUTS = ("mcpp.toml", "mcpp.lock", "Dockerfile", ".dockerignore", "src", "tests", "benchmark/run.py",
          "scripts")
PROFILES = ("portable", "native", "diag")


def log(message):
    print(f"[cetc] {message}", flush=True)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, *, cwd=None, log_to=None, check=True, env=None, timeout=None):
    """Run a command, tee its combined output to log_to, and return (status, output)."""
    started = time.monotonic()
    proc = subprocess.run(command, cwd=cwd, env=env, text=True, timeout=timeout,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if log_to:
        Path(log_to).parent.mkdir(parents=True, exist_ok=True)
        Path(log_to).write_text(f"$ {shlex.join(map(str, command))}\n{proc.stdout}"
                                f"[exit {proc.returncode} after {time.monotonic() - started:.1f}s]\n")
    if check and proc.returncode != 0:
        sys.stdout.write(proc.stdout[-6000:])
        raise SystemExit(f"[cetc] failed ({proc.returncode}): {shlex.join(map(str, command))}")
    return proc.returncode, proc.stdout


def prepare(destination=WORK):
    """Copy the build inputs from the read-only checkout into a fresh work tree."""
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    for name in INPUTS:
        source = SRC / name
        if source.is_dir():
            shutil.copytree(source, destination / name, ignore=shutil.ignore_patterns(
                "target", ".mcpp", "__pycache__"))
        elif source.is_file():
            (destination / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, destination / name)
    return destination


def compile_units(database, work):
    """Compiler and flags of each project unit, keyed by its path relative to the work tree."""
    units = {}
    for entry in json.loads(Path(database).read_text()):
        path = Path(entry["file"])
        try:
            key = path.relative_to(work).as_posix()
        except ValueError:
            key = path.as_posix()
        arguments = entry.get("arguments") or shlex.split(entry.get("command", ""))
        flags = [a for a in arguments[1:]
                 if a.startswith("-") and a != "-c" and not a.startswith(("-o", "-M"))]
        units[key] = {"compiler": arguments[0], "flags": flags}
    return units


def link_lines(build_log):
    """The link command mcpp ran for each program, from its verbose log."""
    links = {}
    for line in Path(build_log).read_text().splitlines():
        if " link-output --output bin/" in line:
            name = line.split(" link-output --output bin/", 1)[1].split()[0]
            links[name] = shlex.split(line.split(" -- ", 2)[-1])
    return links


def build(profile, logs, work=WORK, label=None):
    """mcpp build of one profile; returns the build record (paths, flags, identities)."""
    label = label or profile
    events = logs / f"build-{label}.json"
    verbose = logs / f"build-{label}.log"
    logs.mkdir(parents=True, exist_ok=True)
    with events.open("w") as out, verbose.open("w") as err:
        status = subprocess.run(["mcpp", "build", "--profile", profile, "-v",
                                 "--message-format", "json"],
                                cwd=work, stdout=out, stderr=err).returncode
    if status != 0:
        sys.stdout.write(verbose.read_text()[-8000:])
        raise SystemExit(f"[cetc] mcpp build --profile {profile} failed ({status}); "
                         f"see {verbose.relative_to(OUT) if OUT in verbose.parents else verbose}")
    final = [json.loads(line) for line in events.read_text().splitlines() if line.strip()][-1]
    data = final["data"]
    artifacts = {a["name"]: Path(a["path"]) for a in data["artifacts"]}
    for name in ("tc", "fuzz"):
        if name not in artifacts or not artifacts[name].is_file():
            raise SystemExit(f"[cetc] mcpp reported no {name} binary for profile {profile}")
    compiler = compile_units(data["compileDatabase"], work)
    driver = compiler.get("src/main.cpp", {}).get("compiler")
    _, version = run([driver, "--version"], check=True)
    _, verbose_version = run([driver, "-v"], check=False)
    _, ldd = run(["ldd", str(artifacts["tc"])], check=False)
    _, mcpp_version = run(["mcpp", "--version"])
    record = {
        "profile": profile, "mcpp": mcpp_version.strip(),
        "mcpp_command": data.get("command"),
        "configuration": data.get("configuration"),
        "compiler_path": driver, "compiler_version": version.splitlines()[0],
        "compiler_configuration": [l for l in verbose_version.splitlines()
                                   if l.startswith(("Target:", "Configured with:", "Thread model:",
                                                    "gcc version"))],
        "compile": compiler, "link": link_lines(verbose),
        "runtime_libraries": [l.strip() for l in ldd.splitlines() if "=>" in l],
        "binaries": {name: {"path": str(path), "sha256": sha256(path)}
                     for name, path in artifacts.items()},
        "compile_database": data["compileDatabase"],
    }
    (logs / f"build-info-{label}.json").write_text(json.dumps(record, indent=2) + "\n")
    log(f"built {profile}: tc {record['binaries']['tc']['sha256'][:12]}, "
        f"fuzz {record['binaries']['fuzz']['sha256'][:12]} ({record['compiler_version']})")
    return record


def fresh_dir(path):
    path = Path(path)
    if path.exists() and any(path.iterdir()):
        raise SystemExit(f"[cetc] output directory {path} is not empty")
    path.mkdir(parents=True, exist_ok=True)
    return path


def runner(record, out, logs, extra, mode, timeout):
    info = logs / f"build-info-{record['profile']}.json"
    evidence = sorted(str(p) for p in logs.glob(f"build*-{record['profile']}*"))
    command = [sys.executable, str(WORK / "benchmark/run.py"),
               "--binary", record["binaries"]["tc"]["path"],
               "--fuzz-binary", record["binaries"]["fuzz"]["path"],
               "--build-info", str(info), "--mode", mode, "--timeout", str(timeout),
               "--output", str(out), *extra, "--evidence", *evidence]
    return subprocess.run(command, cwd=WORK).returncode


def regress(record, out, timeout):
    return subprocess.run([sys.executable, str(WORK / "tests/regress.py"),
                           "--binary", record["binaries"]["tc"]["path"],
                           "--output", str(out / "regress.json"),
                           "--timeout", str(timeout)], cwd=WORK).returncode


def benchmark_args(ns):
    return ["--threads", str(ns.threads), "--loops", str(ns.loops), "--seed", str(ns.seed),
            "--scales", *map(str, ns.scales)]


# ---- commands -----------------------------------------------------------------------------

def cmd_build(ns):
    out = fresh_dir(OUT / ns.out)
    prepare()
    record = build(ns.profile, out / "logs")
    for name in ("tc", "fuzz"):
        shutil.copy2(record["binaries"][name]["path"], out / name)
    shutil.copy2(record["compile_database"], out / "compile_commands.json")
    log(f"binaries and logs: {ns.out}")
    return 0


def cmd_test(ns):
    out = fresh_dir(OUT / ns.out)
    prepare()
    record = build("portable", out / "logs")
    status = runner(record, out / "check", out / "logs", benchmark_args(ns), "check", ns.timeout)
    status |= regress(record, out, ns.timeout)
    log("test " + ("passed" if status == 0 else "FAILED"))
    return status


def cmd_sanitize(ns):
    out = fresh_dir(OUT / ns.out)
    prepare()
    record = build("diag", out / "logs")
    # Every module object and both programs must carry the instrumentation.
    flags = {unit: info["flags"] for unit, info in record["compile"].items()}
    missing = [u for u, f in flags.items() if "-fsanitize=address,undefined" not in f]
    unlinked = [n for n in ("tc", "fuzz")
                if "-fsanitize=address,undefined" not in record["link"].get(n, [])]
    if missing or unlinked:
        raise SystemExit(f"[cetc] sanitizer flags missing on units {missing} / links {unlinked}")
    linked = " ".join(record["runtime_libraries"])
    if "libasan" not in linked or "libubsan" not in linked:
        raise SystemExit("[cetc] tc does not load libasan and libubsan")
    log(f"ASan/UBSan on {len(flags)} units and both links")
    env = os.environ.copy()
    env["ASAN_OPTIONS"] = "abort_on_error=0:halt_on_error=1:detect_leaks=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    os.environ.update(env)
    status = runner(record, out / "check", out / "logs", benchmark_args(ns), "check", ns.timeout)
    status |= regress(record, out, ns.timeout)
    log("sanitize " + ("passed" if status == 0 else "FAILED"))
    return status


def cmd_benchmark(ns):
    out = fresh_dir(OUT / ns.out)
    prepare()
    # The runner needs an empty output directory; build logs join it afterwards (and are
    # also inside evidence.zip).
    logs = Path("/tmp/build-logs")
    record = build(ns.profile, logs)
    status = runner(record, out, logs, benchmark_args(ns), "full", ns.timeout)
    shutil.copytree(logs, out / "logs")
    log(f"results: {ns.out}")
    return status


def cmd_run(ns):
    prepare()
    logs = Path("/tmp/run-logs")
    record = build(ns.profile, logs)
    args = ns.args[1:] if ns.args[:1] == ["--"] else ns.args
    return subprocess.run([record["binaries"]["tc"]["path"], *args]).returncode


def unit_compiles(build_log):
    """Project units mcpp compiled in a build, from its verbose log."""
    units = []
    for line in Path(build_log).read_text().splitlines():
        if "__compiler-cap" in line and " -c " in line and "--object" in line:
            path = line.split(" -c ", 1)[1].split()[0]
            units.append(Path(path).name)
    return sorted(units)


def cmd_rebuild(ns):
    """Cold build, then incremental rebuilds after an implementation and an interface edit."""
    out = OUT / ns.out
    logs = out / "logs"
    work = prepare(Path("/tmp/rebuild"))
    report = {}
    record = build("portable", logs, work, "rebuild-cold")
    report["cold"] = unit_compiles(logs / "build-rebuild-cold.log")

    def fuzz_passes(rec):
        return run([rec["binaries"]["fuzz"]["path"]], check=False)[0] == 0

    with (work / "src/cetc.kernels.cpp").open("a") as f:
        f.write("// incremental rebuild check: implementation edit\n")
    record = build("portable", logs, work, "rebuild-impl")
    report["implementation_edit"] = unit_compiles(logs / "build-rebuild-impl.log")
    report["implementation_fuzz"] = fuzz_passes(record)

    with (work / "src/cetc.graph.cppm").open("a") as f:
        f.write("export inline constexpr int kIncrementalRebuildCheck = 1;\n")
    record = build("portable", logs, work, "rebuild-iface")
    report["interface_edit"] = unit_compiles(logs / "build-rebuild-iface.log")
    report["interface_fuzz"] = fuzz_passes(record)

    expected_impl = ["cetc.kernels.cpp"]
    importers = {"cetc.graph.cppm", "cetc.io.cppm", "cetc.kernels.cppm", "cetc.kernels.cpp",
                 "cetc.registry.cppm", "main.cpp", "fuzz.cpp"}
    report["pass"] = (len(report["cold"]) >= 7
                      and report["implementation_edit"] == expected_impl
                      and importers <= set(report["interface_edit"])
                      and report["implementation_fuzz"] and report["interface_fuzz"])
    (out / "rebuild.json").write_text(json.dumps(report, indent=2) + "\n")
    log(f"cold build compiled {len(report['cold'])} units; implementation edit recompiled "
        f"{report['implementation_edit']}; interface edit recompiled {report['interface_edit']}")
    log("rebuild check " + ("passed" if report["pass"] else "FAILED"))
    return 0 if report["pass"] else 1


def cmd_isolation(ns):
    """What the container can observe about its own confinement."""
    out = OUT / ns.out
    status = {}
    cap_eff = next((l.split()[1] for l in Path("/proc/self/status").read_text().splitlines()
                    if l.startswith("CapEff:")), None)
    status["capabilities_effective"] = cap_eff
    status["no_new_privs"] = next((l.split()[1] for l in Path("/proc/self/status").read_text()
                                   .splitlines() if l.startswith("NoNewPrivs:")), None)
    status["uid"], status["gid"] = os.getuid(), os.getgid()

    def writable(path):
        try:
            probe = Path(path) / ".cetc-write-probe"
            probe.write_text("x")
            probe.unlink()
            return True
        except OSError:
            return False

    status["root_fs_writable"] = writable("/")
    status["usr_writable"] = writable("/usr")
    status["mcpp_home_writable"] = writable("/opt/mcpp")
    status["source_writable"] = writable(SRC)
    status["output_writable"] = writable(OUT)
    interfaces = [l.split(":")[0].strip() for l in Path("/proc/net/dev").read_text().splitlines()[2:]]
    status["network_interfaces"] = interfaces
    try:
        socket.create_connection(("1.1.1.1", 443), timeout=3).close()
        status["outbound_connection"] = "succeeded"
    except OSError as error:
        status["outbound_connection"] = f"failed: {error.strerror or error}"
    status["host_compilers_on_path"] = [c for c in ("gcc", "g++", "cc", "c++", "clang", "clang++")
                                        if shutil.which(c)]
    status["mcpp_offline"] = os.environ.get("MCPP_OFFLINE")
    status["docker_socket_present"] = Path("/var/run/docker.sock").exists()
    status["pass"] = (status["capabilities_effective"] == "0000000000000000"
                      and status["no_new_privs"] == "1" and status["uid"] != 0
                      and not status["root_fs_writable"] and not status["usr_writable"]
                      and not status["mcpp_home_writable"] and not status["source_writable"]
                      and status["output_writable"] and interfaces == ["lo"]
                      and status["outbound_connection"].startswith("failed")
                      and not status["host_compilers_on_path"] and status["mcpp_offline"] == "1"
                      and not status["docker_socket_present"])
    (out / "isolation.json").write_text(json.dumps(status, indent=2) + "\n")
    for key, value in status.items():
        log(f"{key}: {value}")
    return 0 if status["pass"] else 1


def cmd_probe(ns):
    """Build and run the C++26 capability probe (reflection, expansion statements, contracts)."""
    out = OUT / ns.out
    logs = out / "logs"
    work = prepare(Path("/tmp/probe")) / "tests/probes/cxx26"
    events = logs / "build-probe-cxx26.json"
    verbose = logs / "build-probe-cxx26.log"
    logs.mkdir(parents=True, exist_ok=True)
    with events.open("w") as o, verbose.open("w") as e:
        status = subprocess.run(["mcpp", "build", "-v", "--message-format", "json"], cwd=work,
                                stdout=o, stderr=e).returncode
    report = {"build_status": status}
    if status == 0:
        final = json.loads(events.read_text().splitlines()[-1])["data"]
        binary = next(a["path"] for a in final["artifacts"] if a["name"] == "probe26")
        for mode in ("reflection", "contract-assert", "precondition"):
            code, text = run([binary, mode], check=False, log_to=logs / f"probe-{mode}.txt")
            report[mode] = {"status": code, "output": text.strip().splitlines()[-6:]}
    # Expected on GCC 16.2.0: reflection works; contract_assert in a module implementation
    # unit enforces (abort); a precondition declared in a module interface is not checked
    # (lost in the BMI), so the out-of-contract call returns normally.
    expected = (status == 0 and report["reflection"]["status"] == 0
                and report["contract-assert"]["status"] != 0
                and any("contract violation" in l for l in report["contract-assert"]["output"]))
    report["precondition_across_module_enforced"] = (
        status == 0 and report["precondition"]["status"] != 0)
    report["pass"] = expected
    (out / "probe-cxx26.json").write_text(json.dumps(report, indent=2) + "\n")
    log(f"C++26 probe: reflection {report.get('reflection', {}).get('status')}, "
        f"contract_assert {report.get('contract-assert', {}).get('status')}, "
        f"interface precondition enforced: {report['precondition_across_module_enforced']}")
    return 0 if expected else 1


def toolchain_words(record):
    """The managed toolchain's own compile and link words, as mcpp passed them."""
    compile_flags = record["compile"]["src/main.cpp"]["flags"]
    compile_words = [w for w in compile_flags if w.startswith(("--sysroot=", "-B", "-isystem"))]
    link_words = [w for w in record["link"]["tc"]
                  if w.startswith(("--sysroot=", "-B", "-L", "-Wl,--dynamic-linker=", "-Wl,-rpath,"))]
    return compile_words, link_words


def cmd_attribution(ns):
    """Controlled migration-overhead runs (SPEC section 10): the reference commit's own runner
    with the managed GCC in C++23 (A) and C++26 (B, and B+ with mcpp's default code-generation
    flags), and the migrated module build (C). Configurations are interleaved per round."""
    out = OUT / ns.out
    logs = out / "logs"
    prepare()
    record = build("portable", logs)
    compile_words, link_words = toolchain_words(record)
    common = ["-O2", "-march=x86-64", "-fopenmp", "-Wall", "-Wextra"]
    mcpp_codegen = ["-ffunction-sections", "-fdata-sections", "-fPIC"]
    reference = {
        "A": ["-std=c++23", *common],
        "B": ["-std=c++26", *common],
        "B+": ["-std=c++26", *common, *mcpp_codegen],
    }
    plan = {"compiler": record["compiler_path"], "compiler_version": record["compiler_version"],
            "toolchain_compile_words": compile_words, "toolchain_link_words": link_words,
            "reference_commit": os.environ.get("CETC_BASELINE_COMMIT"),
            "configurations": {k: v for k, v in reference.items()},
            "C": "mcpp build --profile portable (flags in logs/build-info-portable.json)",
            "runs": ns.runs, "threads": ns.threads, "loops": ns.loops, "scales": ns.scales,
            "seed": ns.seed}
    (out / "plan.json").write_text(json.dumps(plan, indent=2) + "\n")
    bench = ["--threads", str(ns.threads), "--loops", str(ns.loops), "--seed", str(ns.seed),
             "--scales", *map(str, ns.scales)]
    status = 0
    configurations = ("A", "B", "B+", "C")
    for round_ in range(1, ns.runs + 1):
        # Rotate the order each round so no configuration always runs first after a pause.
        shift = (round_ - 1) % len(configurations)
        for name in configurations[shift:] + configurations[:shift]:
            target = out / "runs" / f"{round_:02d}-{name.replace('+', 'plus')}"
            log(f"round {round_}/{ns.runs}: configuration {name}")
            if name == "C":
                rc = runner(record, target, logs, bench, "full", 120)
            else:
                env = dict(os.environ, CXX=shlex.join([record["compiler_path"], *compile_words]),
                           CXXFLAGS=shlex.join(reference[name]), LDFLAGS=shlex.join(link_words),
                           CPPFLAGS="", LDLIBS="")
                rc = subprocess.run([sys.executable, "/baseline/benchmark/run.py", *bench,
                                     "--output", str(target)], cwd="/baseline", env=env).returncode
            status |= rc
    summarize_attribution(out)
    log("attribution runs finished" + ("" if status == 0 else " with failures"))
    return status


# Means below this many seconds sit within a few quanta of the six-decimal output; their
# ratios are not reported.
RELIABLE_SECONDS = 1e-4


def summarize_attribution(out):
    import csv
    import statistics
    means = {}  # (graph, algorithm) -> configuration -> [per-run mean]
    for run_dir in sorted((out / "runs").iterdir()):
        name = run_dir.name.split("-", 1)[1].replace("plus", "+")
        timings = run_dir / "timings.csv"
        if not timings.is_file():
            continue
        with timings.open() as f:
            for row in csv.DictReader(f):
                means.setdefault((row["graph"], row["algorithm"]), {}).setdefault(name, []).append(
                    float(row["seconds"]))
    rows = []
    for (graph, algorithm), by_config in sorted(means.items()):
        entry = {"graph": graph, "algorithm": algorithm}
        for name, values in sorted(by_config.items()):
            entry[name] = {"median": statistics.median(values), "min": min(values),
                           "max": max(values), "runs": len(values)}
        for num, den in (("B", "A"), ("B+", "B"), ("C", "B+"), ("C", "B"), ("C", "A")):
            if num in entry and den in entry:
                d = entry[den]["median"]
                reliable = d >= RELIABLE_SECONDS and entry[num]["median"] >= RELIABLE_SECONDS
                entry[f"{num}/{den}"] = round(entry[num]["median"] / d, 3) if reliable else None
        rows.append(entry)
    (out / "summary.json").write_text(json.dumps(rows, indent=2) + "\n")
    lines = [f"{'graph':7} {'kernel':12} " + " ".join(f"{c:>10}" for c in ("A", "B", "B+", "C"))
             + "   B/A    C/B+   C/A"]
    for e in rows:
        cells = " ".join(f"{e[c]['median']:>10.6f}" if c in e else f"{'-':>10}"
                         for c in ("A", "B", "B+", "C"))
        ratios = " ".join(f"{e.get(k):>6}" if e.get(k) is not None else f"{'n/a':>6}"
                          for k in ("B/A", "C/B+", "C/A"))
        lines.append(f"{e['graph']:7} {e['algorithm']:12} {cells} {ratios}")
    (out / "summary.txt").write_text("\n".join(lines) + "\n")
    print("\n".join(lines), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    def with_bench(p):
        p.add_argument("--threads", type=int, default=4)
        p.add_argument("--loops", type=int, default=10)
        p.add_argument("--seed", type=int, default=0)
        p.add_argument("--scales", type=int, nargs="+", default=[6, 8, 10])
        p.add_argument("--timeout", type=int, default=120)

    p = sub.add_parser("build"); p.add_argument("--profile", choices=PROFILES, default="portable")
    p.add_argument("--out", required=True); p.set_defaults(fn=cmd_build)
    p = sub.add_parser("test"); with_bench(p); p.add_argument("--out", required=True)
    p.set_defaults(fn=cmd_test)
    p = sub.add_parser("sanitize"); with_bench(p); p.add_argument("--out", required=True)
    p.set_defaults(fn=cmd_sanitize, timeout=600)
    p = sub.add_parser("benchmark"); with_bench(p); p.add_argument("--out", required=True)
    p.add_argument("--profile", choices=("portable", "native"), default="portable")
    p.set_defaults(fn=cmd_benchmark)
    p = sub.add_parser("run"); p.add_argument("--profile", choices=("portable", "native"),
                                              default="portable")
    p.add_argument("args", nargs=argparse.REMAINDER); p.set_defaults(fn=cmd_run)
    p = sub.add_parser("attribution"); with_bench(p); p.add_argument("--out", required=True)
    p.add_argument("--runs", type=int, default=5); p.set_defaults(fn=cmd_attribution)
    for name, fn in (("rebuild", cmd_rebuild), ("isolation", cmd_isolation), ("probe", cmd_probe)):
        p = sub.add_parser(name); p.add_argument("--out", required=True); p.set_defaults(fn=fn)
    ns = parser.parse_args()
    return ns.fn(ns)


if __name__ == "__main__":
    sys.exit(main())
