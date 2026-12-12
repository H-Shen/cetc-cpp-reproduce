#!/bin/sh
# Host-facing CLI for the CETC reproduction. Requires only Docker, this checkout and a POSIX
# shell; everything else (mcpp, GCC, Python) runs inside the pinned images. Only `provision`
# uses the network. See README.md and docs/DECISIONS.md.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
MCPP_IMAGE=cetc-cpp26-mcpp:mcpp-2026.12.12.1-gcc-16.2.0
BASELINE_IMAGE=cetc-cpp26-baseline:gcc-15
BASELINE_COMMIT=9aa18d70691d4684a9ca7f700ca0634328b9139e
OUT_ROOT=$ROOT/out
HISTORICAL=$ROOT/benchmark/results/macos-x86_64
# Checkout paths the containers read, mounted read-only; nothing else of the host is visible.
INPUTS="mcpp.toml mcpp.lock Dockerfile .dockerignore src tests benchmark/run.py scripts"

die() { printf 'cetc: error: %s\n' "$*" >&2; exit 2; }
note() { printf 'cetc: %s\n' "$*" >&2; }

usage() {
    cat <<'EOF'
usage: ./scripts/cetc.sh <command> [options]

  provision [--baseline | --baseline-only]
                           build the pinned image (uses the network); --baseline also builds
                           the historical GCC 15 image, --baseline-only builds only that one
  build [--profile P]      mcpp build, P = portable (default), native or diag; copies tc, fuzz,
                           build logs and compile_commands.json to out/build/<time>-<P>/
  test                     deterministic fuzz, the 10 fixtures, RMAT validation (34 algorithms)
                           and CLI/input regressions; out/test/<time>/
  sanitize                 the same checks on the ASan/UBSan diagnostic build; out/sanitize/
  benchmark [options]      the default reproduction; out/benchmark/<time>/ unless --output
                           --threads N (4) --loops N (10) --scales S... (6 8 10) --seed N (0)
                           --profile portable|native (portable) --output NEW_DIR
  run [tc arguments]       build, then run tc; e.g. run -f graph.mtx -a cetc-seq-s -t 4 -l 10
  verify                   offline acceptance suite: isolation, test, sanitize, rebuild,
                           C++26 probe, benchmark, historical results; out/verify/<time>/
  baseline [options]       the unmodified reference commit with its own Makefile and runner in
                           the GCC 15 image (needs provision --baseline); benchmark options
                           except --profile; out/baseline/<time>/
  attribution [options]    controlled migration-overhead runs with the managed GCC: reference
                           source in C++23 (A), C++26 (B, B+ with mcpp codegen flags) and the
                           module build (C), interleaved; --runs N (5) --cpuset LIST plus the
                           benchmark options except --profile; out/attribution/<time>/
  clean [--results] [--images]
                           remove out/build; --results removes all of out/; --images removes
                           this project's two Docker images
  dev                      interactive shell in the pinned image, checkout mounted writable

Every command except provision runs with --network none and installs nothing.
EOF
}

command -v docker >/dev/null 2>&1 || die "docker is not installed or not on PATH"

sha256_of_files() {
    if command -v sha256sum >/dev/null 2>&1; then (cd "$ROOT" && cat "$@" | sha256sum | cut -c1-64)
    else (cd "$ROOT" && cat "$@" | shasum -a 256 | cut -c1-64); fi
}

# An image is valid for the Dockerfile and the manifests whose std caches it warmed.
provision_hash() { sha256_of_files Dockerfile .dockerignore mcpp.toml tests/probes/cxx26/mcpp.toml; }

require_image() {  # image [provision option]
    label=$(docker image inspect --format '{{index .Config.Labels "io.cetc.provision"}}' "$1" 2>/dev/null) ||
        die "image $1 is missing; run ./scripts/cetc.sh provision${2:+ $2}"
    [ "$label" = "$(provision_hash)" ] ||
        die "image $1 was provisioned from another Dockerfile or mcpp.toml; run ./scripts/cetc.sh provision${2:+ $2}"
}

timestamp() { date -u +%Y%m%dT%H%M%SZ; }

# Create and print a fresh output directory; historical evidence is never a target.
fresh_output() {
    dir=$1
    case "$dir" in /*) ;; *) dir=$(pwd -P)/$dir ;; esac
    mkdir -p -- "$dir"
    dir=$(CDPATH='' cd -- "$dir" && pwd -P)
    case "$dir/" in "$HISTORICAL"/*) die "$dir holds historical evidence and is never written" ;; esac
    [ "$dir" != "$ROOT" ] || die "the checkout root is not an output directory"
    [ -z "$(ls -A -- "$dir")" ] || die "output directory $dir is not empty"
    printf '%s\n' "$dir"
}

git_env() {
    commit=unknown tree=unknown dirty=
    if command -v git >/dev/null 2>&1 && git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
        commit=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo unknown)
        tree=$(git -C "$ROOT" rev-parse 'HEAD^{tree}' 2>/dev/null || echo unknown)
        if [ -n "$(git -C "$ROOT" status --porcelain -- . ':(exclude)out' 2>/dev/null)" ]; then
            dirty=1
        else
            dirty=0
        fi
    fi
}

# Run `python3 /src/scripts/task.py ARGS...` in the mcpp image. $1 is the host directory bound
# to /out (empty for none). Confinement: no network, no capabilities, no privilege gain,
# read-only root filesystem, the invoking UID/GID, a private tmpfs, the inputs read-only.
# POSIX sh has no local variables: names used here start with task_ so callers keep theirs.
task() {
    task_out=$1; shift
    require_image "$MCPP_IMAGE"
    git_env
    task_image_id=$(docker image inspect --format '{{.Id}}' "$MCPP_IMAGE")
    task_base=$(docker image inspect --format '{{index .Config.Labels "org.opencontainers.image.base.name"}}' "$MCPP_IMAGE")
    task_arch=$(docker info --format '{{.Architecture}}' 2>/dev/null || echo unknown)
    set -- "$MCPP_IMAGE" python3 /src/scripts/task.py "$@"
    for task_p in $INPUTS; do
        if [ -e "$ROOT/$task_p" ]; then
            set -- --mount "type=bind,source=$ROOT/$task_p,target=/src/$task_p,readonly" "$@"
        fi
    done
    if [ -n "${EXTRA_MOUNT:-}" ]; then set -- --mount "$EXTRA_MOUNT" "$@"; fi
    if [ -n "${CPUSET:-}" ]; then set -- --cpuset-cpus "$CPUSET" "$@"; fi
    if [ -n "$task_out" ]; then set -- --mount "type=bind,source=$task_out,target=/out" "$@"; fi
    set -- --rm --network none --cap-drop ALL --security-opt no-new-privileges --read-only \
        --tmpfs /tmp:rw,exec,nosuid,nodev,size=6g --user "$(id -u):$(id -g)" \
        -e CETC_GIT_COMMIT="$commit" -e CETC_GIT_TREE="$tree" -e CETC_GIT_DIRTY="$dirty" \
        -e CETC_IMAGE="$MCPP_IMAGE" -e CETC_IMAGE_ID="$task_image_id" -e CETC_BASE_IMAGE="$task_base" \
        -e CETC_HOST_ARCH="$task_arch" -e CETC_BASELINE_COMMIT="$BASELINE_COMMIT" \
        -e GITHUB_SHA="${GITHUB_SHA:-}" "$@"
    if [ -t 0 ] && [ -t 1 ]; then set -- -t "$@"; fi
    docker run "$@"
}

cmd_provision() {
    mcpp=1 baseline=0
    for a in "$@"; do
        case "$a" in
            --baseline) baseline=1 ;;
            --baseline-only) baseline=1 mcpp=0 ;;
            *) die "provision: unknown option '$a'" ;;
        esac
    done
    h=$(provision_hash)
    if [ "$mcpp" = 1 ]; then
        note "building $MCPP_IMAGE (downloads mcpp 2026.12.12.1 and GCC 16.2.0)"
        docker build --platform linux/amd64 --target mcpp --label "io.cetc.provision=$h" \
            -t "$MCPP_IMAGE" "$ROOT"
    fi
    if [ "$baseline" = 1 ]; then
        note "building $BASELINE_IMAGE (Ubuntu GCC 15 and Make for the historical recipe)"
        docker build --platform linux/amd64 --target baseline --label "io.cetc.provision=$h" \
            -t "$BASELINE_IMAGE" "$ROOT"
    fi
    note "provisioned; other commands run offline"
}

# Benchmark options; sets THREADS LOOPS SEED SCALES PROFILE OUTPUT.
parse_bench() {
    allow_profile=$1; shift
    THREADS=4 LOOPS=10 SEED=0 SCALES="6 8 10" PROFILE=portable OUTPUT=
    while [ $# -gt 0 ]; do
        case "$1" in
            --threads|--loops|--seed)
                [ $# -ge 2 ] || die "$1 needs a value"
                case "$2" in ''|*[!0-9]*) die "$1 needs a non-negative integer, got '$2'" ;; esac
                case "$1" in --threads) THREADS=$2 ;; --loops) LOOPS=$2 ;; --seed) SEED=$2 ;; esac
                shift 2 ;;
            --scales)
                shift; SCALES=
                while [ $# -gt 0 ]; do
                    case "$1" in
                        --*) break ;;
                        ''|*[!0-9]*) die "--scales needs integers, got '$1'" ;;
                    esac
                    SCALES="$SCALES $1"; shift
                done
                [ -n "$SCALES" ] || die "--scales needs at least one value" ;;
            --profile)
                [ "$allow_profile" = 1 ] || die "--profile is not accepted here"
                [ $# -ge 2 ] || die "--profile needs a value"
                case "$2" in portable|native) PROFILE=$2 ;; *) die "--profile must be portable or native" ;; esac
                shift 2 ;;
            --output)
                [ $# -ge 2 ] || die "--output needs a directory"
                OUTPUT=$2; shift 2 ;;
            *) die "unknown option '$1'" ;;
        esac
    done
}

cmd_build() {
    profile=portable
    while [ $# -gt 0 ]; do
        case "$1" in
            --profile)
                [ $# -ge 2 ] || die "--profile needs a value"
                case "$2" in portable|native|diag) profile=$2 ;; *) die "unknown profile '$2'" ;; esac
                shift 2 ;;
            *) die "build: unknown option '$1'" ;;
        esac
    done
    out=$(fresh_output "$OUT_ROOT/build/$(timestamp)-$profile")
    task "$out" build --profile "$profile" --out .
    note "output: ${out#"$ROOT"/}"
}

cmd_check() {  # test | sanitize
    name=$1; shift
    [ $# -eq 0 ] || die "$name takes no options"
    out=$(fresh_output "$OUT_ROOT/$name/$(timestamp)")
    status=0
    task "$out" "$name" --out . || status=$?
    note "output: ${out#"$ROOT"/} (exit $status)"
    return "$status"
}

cmd_benchmark() {
    parse_bench 1 "$@"
    out=$(fresh_output "${OUTPUT:-$OUT_ROOT/benchmark/$(timestamp)}")
    status=0
    # shellcheck disable=SC2086  # SCALES holds validated integers
    task "$out" benchmark --out . --profile "$PROFILE" --threads "$THREADS" --loops "$LOOPS" \
        --seed "$SEED" --scales $SCALES || status=$?
    note "results: $out (exit $status)"
    return "$status"
}

cmd_run() {
    # Only the -f input is shared, read-only at /input/<name>; its argument is rewritten.
    count=$#
    i=0
    EXTRA_MOUNT=
    while [ "$i" -lt "$count" ]; do
        a=$1; shift; i=$((i + 1))
        if [ "$a" = -f ] && [ "$i" -lt "$count" ]; then
            file=$1; shift; i=$((i + 1))
            [ -f "$file" ] && [ -r "$file" ] || die "input graph '$file' is not a readable file"
            dir=$(CDPATH='' cd -- "$(dirname -- "$file")" && pwd -P)
            name=$(basename -- "$file")
            case "$dir/$name" in *,*) die "input path must not contain a comma: $dir/$name" ;; esac
            EXTRA_MOUNT="type=bind,source=$dir/$name,target=/input/$name,readonly"
            set -- "$@" -f "/input/$name"
        else
            set -- "$@" "$a"
        fi
    done
    task "" run -- "$@"
}

cmd_verify() {
    [ $# -eq 0 ] || die "verify takes no options"
    require_image "$MCPP_IMAGE"
    out=$(fresh_output "$OUT_ROOT/verify/$(timestamp)")
    summary=$out/summary.txt
    failed=0
    for step in isolation test sanitize rebuild probe benchmark; do
        mkdir -p "$out/$step"
        note "verify: $step"
        start=$(date +%s)
        if task "$out/$step" "$step" --out . > "$out/$step.log" 2>&1; then rc=0; else rc=$?; failed=1; fi
        printf '%-11s exit %-3s %5ss  out/verify/%s/%s\n' "$step" "$rc" "$(($(date +%s) - start))" \
            "$(basename "$out")" "$step" >> "$summary"
        tail -n 2 "$out/$step.log" >&2 || true
    done
    if command -v git >/dev/null 2>&1 && git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
        if git -C "$ROOT" diff --quiet HEAD -- benchmark/results/macos-x86_64 &&
            [ -z "$(git -C "$ROOT" status --porcelain -- benchmark/results/macos-x86_64)" ]; then
            printf '%-11s exit 0        tracked files unchanged (git)\n' historical >> "$summary"
        else
            printf '%-11s exit 1        tracked files modified\n' historical >> "$summary"; failed=1
        fi
    else
        printf '%-11s skipped       git unavailable\n' historical >> "$summary"
    fi
    cat "$summary" >&2
    if [ "$failed" = 0 ]; then note "verify passed: ${out#"$ROOT"/}"; else note "verify FAILED: ${out#"$ROOT"/}"; fi
    return "$failed"
}

cmd_baseline() {
    parse_bench 0 "$@"
    require_image "$BASELINE_IMAGE" --baseline
    command -v git >/dev/null 2>&1 || die "baseline needs git to export commit $BASELINE_COMMIT"
    out=$(fresh_output "${OUTPUT:-$OUT_ROOT/baseline/$(timestamp)}")
    src=$(mktemp -d)
    trap 'rm -rf "$src"' EXIT
    git -C "$ROOT" archive "$BASELINE_COMMIT" | tar -x -C "$src"
    chmod -R a+rX "$src"
    printf '%s\n' "$BASELINE_COMMIT" > "$out/commit.txt"
    status=0
    docker run --rm --network none --cap-drop ALL --security-opt no-new-privileges --read-only \
        --tmpfs /tmp:rw,exec,nosuid,nodev,size=2g --user "$(id -u):$(id -g)" \
        --mount "type=bind,source=$src,target=/src,readonly" \
        --mount "type=bind,source=$out,target=/out" "$BASELINE_IMAGE" sh -c '
            set -e
            cp -r /src /tmp/w && cd /tmp/w
            cp /etc/cetc-packages.txt /out/packages.txt
            make benchmark CXX=g++-15 ARCH=x86-64 THREADS="$1" LOOPS="$2" SEED="$3" \
                SCALES="$4" RESULTS=/out/benchmark
            mkdir -p .build
            g++-15 -std=c++23 -O1 -g -fopenmp -Wall -Wextra -fsanitize=address,undefined \
                -fno-sanitize-recover=all fuzz.cpp -o .build/fuzz-sanitize
            .build/fuzz-sanitize > /out/fuzz-sanitize.txt 2>&1
            cat /out/fuzz-sanitize.txt' \
        sh "$THREADS" "$LOOPS" "$SEED" "${SCALES# }" || status=$?
    note "baseline results: $out (exit $status)"
    return "$status"
}

cmd_attribution() {
    runs=5 CPUSET=
    set -- "$@" --end-of-options
    while [ "$1" != --end-of-options ]; do
        case "$1" in
            --runs)
                case "${2:-}" in ''|*[!0-9]*|0) die "--runs needs a positive integer" ;; esac
                runs=$2; shift 2 ;;
            --cpuset)
                case "${2:-}" in ''|*[!0-9,-]*) die "--cpuset needs a CPU list such as 0-7" ;; esac
                CPUSET=$2; shift 2 ;;
            *) set -- "$@" "$1"; shift ;;
        esac
    done
    shift
    parse_bench 0 "$@"
    command -v git >/dev/null 2>&1 || die "attribution needs git to export commit $BASELINE_COMMIT"
    out=$(fresh_output "${OUTPUT:-$OUT_ROOT/attribution/$(timestamp)}")
    src=$(mktemp -d)
    trap 'rm -rf "$src"' EXIT
    git -C "$ROOT" archive "$BASELINE_COMMIT" | tar -x -C "$src"
    chmod -R a+rX "$src"
    EXTRA_MOUNT="type=bind,source=$src,target=/baseline,readonly"
    printf 'commit %s\ncpuset %s\n' "$BASELINE_COMMIT" "${CPUSET:-none}" > "$out/settings.txt"
    status=0
    # shellcheck disable=SC2086  # SCALES holds validated integers
    task "$out" attribution --out . --runs "$runs" --threads "$THREADS" --loops "$LOOPS" \
        --seed "$SEED" --scales $SCALES || status=$?
    note "attribution results: $out (exit $status)"
    return "$status"
}

cmd_clean() {
    results=0 images=0
    for a in "$@"; do
        case "$a" in --results) results=1 ;; --images) images=1 ;; *) die "clean: unknown option '$a'" ;; esac
    done
    rm -rf -- "$OUT_ROOT/build"
    note "removed out/build"
    if [ "$results" = 1 ]; then rm -rf -- "$OUT_ROOT"; note "removed out/"; fi
    if [ "$images" = 1 ]; then
        for i in "$MCPP_IMAGE" "$BASELINE_IMAGE"; do
            if docker image inspect "$i" >/dev/null 2>&1; then
                docker image rm "$i" >/dev/null
                note "removed image $i"
            fi
        done
    fi
}

cmd_dev() {
    require_image "$MCPP_IMAGE"
    docker run --rm -it --network none --cap-drop ALL --security-opt no-new-privileges --read-only \
        --tmpfs /tmp:rw,exec,nosuid,nodev,size=6g --user "$(id -u):$(id -g)" \
        --mount "type=bind,source=$ROOT,target=/work" -w /work "$MCPP_IMAGE" bash
}

[ $# -gt 0 ] || { usage >&2; exit 2; }
cmd=$1; shift
case "$cmd" in
    provision) cmd_provision "$@" ;;
    build) cmd_build "$@" ;;
    test|sanitize) cmd_check "$cmd" "$@" ;;
    benchmark) cmd_benchmark "$@" ;;
    run) cmd_run "$@" ;;
    verify) cmd_verify "$@" ;;
    baseline) cmd_baseline "$@" ;;
    attribution) cmd_attribution "$@" ;;
    clean) cmd_clean "$@" ;;
    -h|--help|help) usage ;;
    dev) cmd_dev "$@" ;;
    *) usage >&2; exit 2 ;;
esac
