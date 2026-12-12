# Toolchain, capabilities and measurements

Exact pins, build commands, capability findings and measurements (2026-12-12). Decisions and
their reasons are in [`DECISIONS.md`](DECISIONS.md).

## 1. Pins and provenance

| Item | Pin |
| --- | --- |
| Base image | `ubuntu@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd` (Ubuntu 26.04.1 LTS, linux/amd64) |
| Distribution packages | Ubuntu snapshot `20261211T000000Z`: `python3=3.14.3-0ubuntu2` (Python 3.14.4); `ca-certificates=20261130ubuntu0.26.04.1` from the base image's archive configuration, needed to reach the snapshot over HTTPS |
| mcpp | 2026.12.12.1 (tag commit `15e1dba5b2feea7477b7eb17349422f1e2f2194a`); asset `mcpp-2026.12.12.1-linux-x86_64.tar.gz`, SHA-256 `35f5da6b7f630fa97ab9fb71fff5e55c3b3c5edc322225b7b9d2ecc5f7b6ff8d`; bundles xlings 2026.12.5.3 |
| Compiler | `gcc@16.2.0`, `g++ (xlings-fromsource) 16.2.0`, `x86_64-linux-gnu`, configured `--enable-languages=c,c++ --disable-multilib --disable-lto --enable-threads=posix --enable-libsanitizer` |
| Companions (managed) | glibc 2.44.3, binutils 2.47, linux-headers 6.18.64, gcc-runtime 15.1.0, ninja 1.13.2-mcpp.1, patchelf 0.19.3 |
| stdexec | upstream commit `225947df8188fe48ebf04f5fd5084cf4bf76f7df` (2026-12-12), GitHub archive SHA-256 `a64a99057194d97fb35c19f98c1c774b96e154c8558c52dae293f34bcdfebc33`, headers in `/opt/stdexec/include`; Apache-2.0 with LLVM exception |
| Language mode | `-std=c++26`; `tests/fuzz.cpp` asserts `__cplusplus > 202302L` |
| Baseline image | same base and snapshot, `g++-15 (Ubuntu 15.2.0-16ubuntu1) 15.2.0`, GNU Make 4.4.1 |
| Docker (this host) | Docker 29.10.2, linux/amd64, kernel 7.0.0-48-generic |

The mcpp checksum is the one upstream publishes in `SHA256SUMS`; upstream ships no signature, so
it detects corruption or substitution after publication, not a compromised release. stdexec
publishes no checksums; its pin is the commit plus the SHA-256 of GitHub's archive, computed
when pinned. `mcpp toolchain install gcc 16.2.0` downloads through xlings from the package index
as served at provisioning time; a later rebuild may get a newer packaging revision of the same
versions, so `verify` re-checks behaviour, not bytes. Each run records the image ID.

## 2. Build commands (inside the container)

`scripts/task.py` copies the inputs to `/tmp/work` and runs
`mcpp build --profile portable -v --message-format json` (or `native`, `diag`) offline. Every
unit's flags, both link lines and `ldd` of `tc` are recorded in `logs/build-info-<profile>.json`.
Effective words for `src/main.cpp` (portable):

```text
g++ -std=c++26 -fmodules -O2 -ffunction-sections -fdata-sections -fPIC
    -isystem<linux-headers> --sysroot=<mcpp subos> -B<binutils>
    -isystem/opt/stdexec/include -Wall -Wextra -march=x86-64 -c src/main.cpp
```

The diagnostic profile adds `-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all` to
every unit (the `std` module included) and to both links. `tc` loads `libstdc++`, `libgcc_s`
from the managed GCC and `libm`, `libc` from the managed glibc (no libgomp any more); `diag`
adds `libasan` and `libubsan`.

## 3. Capability findings

From disposable containers on the pinned image. The probe programs were removed after the
migration; their results stand here.

| Capability | Result |
| --- | --- |
| Named modules, `import std`, std types across modules, two programs sharing modules | pass |
| `#include` of C headers (global module fragment) mixed with `import std` | pass |
| ASan/UBSan profile | pass; ASan reports a heap overflow, LSan a leak, under `--cap-drop ALL` |
| mcpp default `-static-libstdc++` with ASan | 780 duplicated libstdc++ symbols; resolved with `cxx_runtime = "toolchain-coupled"` |
| Incremental rebuild | implementation edit recompiles 1 unit; interface edit recompiles all importers |
| Offline rebuild, read-only home, `--network none` | pass for warmed configurations; an unwarmed `std` BMI fails with `lock-unavailable`, no download |
| `-march=native` | reuses the warmed `std` BMI (`-march` is not a dialect flag) |
| `std::execution` senders in libstdc++ 16.2 | **absent**: `__cpp_lib_senders` undefined; `<execution>` has only C++17 parallel algorithms |
| `std::function_ref` (P0792) | present (`__cpp_lib_function_ref 202603L`); used by `cetc.parallel` |
| stdexec v0.11.0 under `-fmodules` | **GCC 16.2 internal compiler error** (`transfer_defining_module` from `duplicate_decls`, at `stdexec/__detail/__query.hpp:167`, `inline constexpr forwarding_query_t forwarding_query{}`), in a module unit and in a plain unit alike; without `-fmodules` it compiles and runs. Upstream `225947df` compiles |
| Static reflection (P2996), annotations (P3394), expansion statements (P1306) across modules | pass with `-freflection` (a dialect flag that also changes the `std` module); annotation values need `std::define_static_string`; a `template for` range needs `static constexpr` storage |
| `contract_assert` in a module implementation unit | enforced; link needs `-lstdc++exp` |
| `pre`/`post` on a declaration in a module interface | **not enforced** (lost in the BMI); repeating it on the definition is rejected; an `inline` function with an interface contract fails to link (`__tu_has_violation`) |
| Compile-time comparison of another unit's function address under `-fsanitize=undefined` | not a constant expression; see DECISIONS D4 |
| ThreadSanitizer, OpenMP build | false race reports on correctly synchronized OpenMP code in every run that started (libgomp's synchronization is invisible to TSan); not usable |
| ThreadSanitizer, stdexec build | clean on the fuzz test and on all 35 algorithms (RMAT 10, 4 threads); a planted race is reported in 5 of 5 runs with its source line. Needs ASLR disabled (`personality(ADDR_NO_RANDOMIZE)`), which Docker's default seccomp profile refuses; run with `seccomp=unconfined` in a disposable container |

## 4. Correctness evidence

Baseline (unmodified `9aa18d7`, Ubuntu GCC 15.2.0, C++23, `ARCH=x86-64`, offline): `make
benchmark` and the ASan/UBSan fuzz passed; its 13 graph SHA-256 values equal the historical
macOS results, and `benchmark/run.py` requires them at seed 0.

Current (`./scripts/cetc.sh verify`, stdexec build):

| Step | Result |
| --- | --- |
| isolation | CapEff 0, NoNewPrivs 1, non-root UID, only `lo`, read-only root filesystem |
| test | fuzz passes with 4 observed worker threads; 10 fixtures × 35 algorithms × {1, 4} threads; RMAT 6/8/10 × 34 algorithms with 9,100 / 39,602 / 187,855 triangles and the baseline graph hashes; 39/39 regressions |
| sanitize | ASan+UBSan on all 10 units (`cetc.parallel.cpp` included) and both links; same checks, no report |
| benchmark | default reproduction passes |
| historical | `benchmark/results/macos-x86_64/` unchanged |

## 5. Performance

All controlled measurements: i9-13900K, container cpuset 0–15 (the eight P-cores with SMT),
`powersave` governor, desktop not otherwise idle, builds interleaved per round with alternating
order, medians across rounds with (min–max). The cpuset is a measurement setting, not part of
the default reproduction.

### 5.1 OpenMP → stdexec (parallel kernels)

The parallel kernels of commit `4e22333` (OpenMP) against the current tree (stdexec), both
built by the same image with the same flags (`portable`), run alternately in one container.
RMAT 12 and 14 at seed 0 (the default scales are too small for the parallel kernels), 4 and 16
threads, 5 rounds of `tc -l 10` per kernel; milliseconds, median of the round means
(min–max). `wp` and `wdp` were left out (over 1 s per run on RMAT 14). Triangle counts were
identical in every run.

| Graph | Threads | Kernel | OpenMP | stdexec | stdexec/OpenMP |
| --- | ---: | --- | ---: | ---: | ---: |
| rmat12 | 4 | `cetc-sm` | 4.53 (4.49–6.07) | 4.89 (4.69–6.11) | 1.079 |
| rmat12 | 4 | `ebdp` | 33.25 (32.95–65.87) | 31.19 (30.76–40.49) | 0.938 |
| rmat12 | 4 | `ebp` | 63.68 (63.43–95.52) | 70.74 (68.09–109.99) | 1.111 |
| rmat12 | 4 | `ehdp` | 2.06 (2.00–3.85) | 2.16 (2.09–3.65) | 1.051 |
| rmat12 | 4 | `ehp` | 3.95 (3.92–7.36) | 4.06 (3.94–7.55) | 1.029 |
| rmat12 | 4 | `emdp` | 12.04 (10.65–16.24) | 12.65 (10.72–20.87) | 1.050 |
| rmat12 | 4 | `emp` | 26.18 (21.97–42.46) | 25.72 (21.61–43.15) | 0.982 |
| rmat12 | 4 | `etdp` | 29.28 (29.24–43.37) | 30.15 (30.06–42.83) | 1.030 |
| rmat12 | 4 | `etp` | 53.30 (52.99–72.68) | 54.24 (53.74–78.97) | 1.018 |
| rmat12 | 16 | `cetc-sm` | 1.75 (1.69–2.87) | 1.88 (1.75–3.46) | 1.074 |
| rmat12 | 16 | `ebdp` | 12.41 (10.85–24.48) | 12.66 (11.12–26.19) | 1.019 |
| rmat12 | 16 | `ebp` | 26.65 (22.88–48.70) | 24.81 (22.93–51.77) | 0.931 |
| rmat12 | 16 | `ehdp` | 1.07 (1.03–1.74) | 1.06 (1.03–2.03) | 0.985 |
| rmat12 | 16 | `ehp` | 1.87 (1.83–3.14) | 1.85 (1.82–3.51) | 0.993 |
| rmat12 | 16 | `emdp` | 3.77 (3.74–8.52) | 3.68 (3.66–10.08) | 0.976 |
| rmat12 | 16 | `emp` | 7.65 (7.56–16.35) | 7.50 (7.40–15.55) | 0.981 |
| rmat12 | 16 | `etdp` | 17.52 (10.82–18.40) | 11.55 (10.90–18.15) | 0.659 |
| rmat12 | 16 | `etp` | 23.19 (18.94–30.02) | 25.90 (19.09–30.59) | 1.117 |
| rmat14 | 4 | `cetc-sm` | 30.25 (23.07–41.76) | 29.27 (24.94–30.06) | 0.968 |
| rmat14 | 4 | `ebdp` | 275.48 (224.65–294.11) | 238.95 (210.65–281.35) | 0.867 |
| rmat14 | 4 | `ebp` | 485.00 (431.67–607.63) | 492.10 (458.96–533.43) | 1.015 |
| rmat14 | 4 | `ehdp` | 26.58 (13.12–26.64) | 22.19 (13.26–35.06) | 0.835 |
| rmat14 | 4 | `ehp` | 51.36 (25.94–52.81) | 39.46 (25.92–43.42) | 0.768 |
| rmat14 | 4 | `emdp` | 97.76 (68.29–101.17) | 83.89 (68.70–98.91) | 0.858 |
| rmat14 | 4 | `emp` | 145.00 (140.95–206.44) | 151.24 (140.38–218.38) | 1.043 |
| rmat14 | 4 | `etdp` | 238.10 (193.21–266.89) | 216.60 (196.03–284.54) | 0.910 |
| rmat14 | 4 | `etp` | 451.48 (348.08–487.17) | 405.17 (350.08–479.23) | 0.897 |
| rmat14 | 16 | `cetc-sm` | 12.58 (8.31–14.66) | 11.91 (8.64–16.75) | 0.947 |
| rmat14 | 16 | `ebdp` | 107.66 (78.53–112.55) | 102.09 (78.04–134.67) | 0.948 |
| rmat14 | 16 | `ebp` | 211.24 (154.09–249.88) | 212.64 (148.26–213.59) | 1.007 |
| rmat14 | 16 | `ehdp` | 11.07 (6.74–12.75) | 9.88 (6.71–11.94) | 0.892 |
| rmat14 | 16 | `ehp` | 22.73 (14.47–26.18) | 21.70 (13.81–28.50) | 0.955 |
| rmat14 | 16 | `emdp` | 34.25 (24.44–36.55) | 35.38 (28.27–36.80) | 1.033 |
| rmat14 | 16 | `emp` | 76.17 (49.63–95.43) | 68.53 (48.28–92.79) | 0.900 |
| rmat14 | 16 | `etdp` | 100.92 (77.01–135.64) | 109.06 (72.76–120.04) | 1.081 |
| rmat14 | 16 | `etp` | 179.70 (124.73–198.25) | 166.35 (125.07–198.88) | 0.926 |

Geometric mean of the 36 ratios: 0.964. Two rows exceeded 1.10 and were re-run for 15
rounds (RMAT 12):

| Threads | Kernel | OpenMP | stdexec | ratio |
| ---: | --- | ---: | ---: | ---: |
| 4 | `cetc-sm` | 4.53 (4.47–7.90) | 4.96 (4.73–10.20) | 1.096 |
| 4 | `ebp` | 63.64 (63.43–91.92) | 68.43 (67.94–103.08) | 1.075 |
| 4 | `etp` | 53.43 (52.99–92.11) | 54.54 (53.73–89.51) | 1.021 |
| 16 | `cetc-sm` | 1.87 (1.69–9.77) | 1.97 (1.75–11.77) | 1.049 |
| 16 | `ebp` | 24.98 (22.82–43.48) | 24.57 (22.90–42.74) | 0.984 |
| 16 | `etp` | 20.58 (18.87–68.58) | 22.30 (19.12–45.58) | 1.083 |

**Reading.** On RMAT 14, stdexec is level or faster in most rows. On RMAT 12 at 4 threads,
`ebp` and `cetc-sm` are reproducibly 7–10% slower (the stdexec minima lie above the OpenMP
medians); `etp` at 16 threads was noise (1.02–1.08, equal minima). No reproducible regression
exceeds 10%. One hypothesis, that idle OpenMP workers spin between regions while the stdexec
pool's workers sleep, was tested with `OMP_WAIT_POLICY=passive` and not supported (the
OpenMP times did not rise); that run was taken under heavier background load, so the cause
of the small RMAT 12 differences remains open. The variance (max often 1.5–2× the min) comes
from the shared desktop; the medians, not single runs, carry the comparison.

### 5.2 Module migration at fixed compiler (OpenMP build, before the stdexec change)

Seven rounds of the default suite (4 threads, 10 repetitions); A = reference commit in C++23,
B = C++26, B+ = B with mcpp's codegen flags, C = the module build; milliseconds:

| Graph | Kernel | A (C++23) | B (C++26) | B+ (B + mcpp codegen) | C (modules) | B/A | C/B+ | C/A |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| rmat6 | `fh` | 0.020 (0.019–0.030) | 0.019 (0.018–0.021) | 0.020 (0.019–0.022) | 0.020 (0.019–0.021) | n/a | n/a | n/a |
| rmat6 | `cetc-seq` | 0.121 (0.114–0.155) | 0.115 (0.111–0.126) | 0.122 (0.115–0.139) | 0.121 (0.119–0.129) | 0.950 | 0.992 | 1.000 |
| rmat6 | `cetc-seq-fe` | 0.022 (0.021–0.024) | 0.022 (0.021–0.025) | 0.022 (0.021–0.024) | 0.022 (0.021–0.023) | n/a | n/a | n/a |
| rmat6 | `cetc-seq-s` | 0.026 (0.025–0.029) | 0.026 (0.025–0.027) | 0.027 (0.025–0.029) | 0.026 (0.025–0.027) | n/a | n/a | n/a |
| rmat6 | `cetc-seq-sr` | 0.026 (0.025–0.028) | 0.026 (0.025–0.028) | 0.026 (0.025–0.028) | 0.026 (0.025–0.027) | n/a | n/a | n/a |
| rmat6 | `cetc-sm` | 0.028 (0.026–0.035) | 0.028 (0.027–0.030) | 0.027 (0.024–0.033) | 0.026 (0.024–0.029) | n/a | n/a | n/a |
| rmat8 | `fh` | 0.106 (0.104–0.119) | 0.106 (0.099–0.119) | 0.104 (0.101–0.122) | 0.103 (0.100–0.109) | 1.000 | 0.990 | 0.972 |
| rmat8 | `cetc-seq` | 0.955 (0.936–1.031) | 0.962 (0.925–1.006) | 0.978 (0.963–1.066) | 0.981 (0.970–1.040) | 1.007 | 1.003 | 1.027 |
| rmat8 | `cetc-seq-fe` | 0.118 (0.115–0.127) | 0.118 (0.115–0.124) | 0.116 (0.114–0.125) | 0.115 (0.112–0.118) | 1.000 | 0.991 | 0.975 |
| rmat8 | `cetc-seq-s` | 0.144 (0.142–0.158) | 0.152 (0.144–0.163) | 0.147 (0.142–0.159) | 0.147 (0.143–0.155) | 1.056 | 1.000 | 1.021 |
| rmat8 | `cetc-seq-sr` | 0.146 (0.145–0.158) | 0.150 (0.143–0.163) | 0.148 (0.142–0.160) | 0.146 (0.142–0.156) | 1.027 | 0.986 | 1.000 |
| rmat8 | `cetc-sm` | 0.158 (0.137–0.180) | 0.148 (0.130–0.158) | 0.136 (0.134–0.155) | 0.134 (0.129–0.148) | 0.937 | 0.985 | 0.848 |
| rmat10 | `fh` | 0.589 (0.560–0.596) | 0.553 (0.542–0.600) | 0.557 (0.531–0.594) | 0.569 (0.528–0.589) | 0.939 | 1.022 | 0.966 |
| rmat10 | `cetc-seq` | 6.688 (6.334–10.672) | 6.447 (6.286–7.036) | 6.421 (6.199–7.318) | 6.607 (6.278–6.983) | 0.964 | 1.029 | 0.988 |
| rmat10 | `cetc-seq-fe` | 0.632 (0.578–0.653) | 0.606 (0.591–0.658) | 0.594 (0.573–0.681) | 0.612 (0.573–0.645) | 0.959 | 1.030 | 0.968 |
| rmat10 | `cetc-seq-s` | 0.753 (0.675–0.764) | 0.716 (0.700–0.757) | 0.694 (0.683–0.797) | 0.738 (0.677–1.211) | 0.951 | 1.063 | 0.980 |
| rmat10 | `cetc-seq-sr` | 0.749 (0.672–0.758) | 0.712 (0.693–0.763) | 0.700 (0.686–0.843) | 0.747 (0.687–1.117) | 0.951 | 1.067 | 0.997 |
| rmat10 | `cetc-sm` | 1.071 (1.002–1.145) | 0.957 (0.859–1.108) | 0.963 (0.859–1.306) | 1.001 (0.880–1.138) | 0.894 | 1.039 | 0.935 |

No stable kernel regressed by more than 10%: C/B+ (modules alone) 0.98–1.07, C/A 0.85–1.03; the
largest C/B+ values come from single slow runs. Small inputs, so the result is "no detectable
overhead", not a speedup. The GCC 15 baseline was measured once, unpinned, and is not a
controlled comparison.

## 6. Known limitations

- `pre`/`post` on module-interface declarations are not enforced by GCC 16.2.0.
- stdexec is pinned to an untagged upstream commit, because the v0.11.0 tag crashes GCC 16.2
  under `-fmodules`; move to the next tag that compiles.
- mcpp adds `-ffunction-sections -fdata-sections -fPIC` to every unit; no measurable effect
  (§5.2).
- The `import std` caches are warmed for `mcpp.toml` at provisioning time; changing it requires
  `./scripts/cetc.sh provision` again (the wrapper detects this through the image label).
- `fuzz` draws graphs with libstdc++'s distributions; the sequence is not guaranteed identical
  across standard libraries (correctness is checked against a brute-force reference either way).
- TSan is not part of `verify`. It works with the stdexec pool (§3), whose synchronization is
  ordinary instrumented C++, but on this kernel (high ASLR entropy) it must disable ASLR, which
  Docker's default seccomp profile does not allow; the project's containers keep that profile.
  An earlier OpenMP measurement had counted TSan's start-up failures (`FATAL: ... unable to
  disable ASLR`, exit code 66) as clean runs; corrected: libgomp gave false reports whenever
  TSan ran.
- Only linux/amd64 is supported. Docker Desktop on macOS gives virtualized timings; emulated
  amd64 on ARM is for correctness only.
