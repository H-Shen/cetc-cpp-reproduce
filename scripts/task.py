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
import subprocess
import sys
import time

SRC = Path("/src")
OUT = Path("/out")
WORK = Path("/tmp/work")
# The inputs a build or run reads; nothing else of the checkout enters the work tree.
INPUTS = ("mcpp.toml", "Dockerfile", ".dockerignore", "src", "tests", "benchmark/run.py", "scripts")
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


def prepare():
    """Copy the build inputs from the read-only checkout into a fresh work tree."""
    if WORK.exists():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True)
    for name in INPUTS:
        source = SRC / name
        if source.is_dir():
            shutil.copytree(source, WORK / name, ignore=shutil.ignore_patterns(
                "target", ".mcpp", "__pycache__"))
        elif source.is_file():
            (WORK / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, WORK / name)


def compile_units(database):
    """Compiler and flags of each project unit, keyed by its path relative to the work tree."""
    units = {}
    for entry in json.loads(Path(database).read_text()):
        path = Path(entry["file"])
        try:
            key = path.relative_to(WORK).as_posix()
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


def build(profile, logs):
    """mcpp build of one profile; returns the build record (paths, flags, identities)."""
    events = logs / f"build-{profile}.json"
    verbose = logs / f"build-{profile}.log"
    logs.mkdir(parents=True, exist_ok=True)
    with events.open("w") as out, verbose.open("w") as err:
        status = subprocess.run(["mcpp", "build", "--profile", profile, "-v",
                                 "--message-format", "json"],
                                cwd=WORK, stdout=out, stderr=err).returncode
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
    compiler = compile_units(data["compileDatabase"])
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
    (logs / f"build-info-{profile}.json").write_text(json.dumps(record, indent=2) + "\n")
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
    os.environ.update(ASAN_OPTIONS="abort_on_error=0:halt_on_error=1:detect_leaks=1",
                      UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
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


def cmd_isolation(ns):
    """The container's confinement as seen from inside: no network, no capabilities, read-only."""
    status = Path("/proc/self/status").read_text().splitlines()
    field = lambda name: next(l.split()[1] for l in status if l.startswith(name + ":"))
    interfaces = [l.split(":")[0].strip() for l in Path("/proc/net/dev").read_text().splitlines()[2:]]
    try:
        Path("/.cetc-write-probe").write_text("x")
        root_writable = True
    except OSError:
        root_writable = False
    report = {"capabilities_effective": field("CapEff"), "no_new_privs": field("NoNewPrivs"),
              "uid": os.getuid(), "network_interfaces": interfaces,
              "root_fs_writable": root_writable}
    report["pass"] = (report["capabilities_effective"] == "0" * 16
                      and report["no_new_privs"] == "1" and report["uid"] != 0
                      and interfaces == ["lo"] and not root_writable)
    (OUT / ns.out / "isolation.json").write_text(json.dumps(report, indent=2) + "\n")
    for key, value in report.items():
        log(f"{key}: {value}")
    return 0 if report["pass"] else 1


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
    p = sub.add_parser("isolation"); p.add_argument("--out", required=True)
    p.set_defaults(fn=cmd_isolation)
    ns = parser.parse_args()
    return ns.fn(ns)


if __name__ == "__main__":
    sys.exit(main())
