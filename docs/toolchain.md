# Toolchain, capabilities and measurements

Exact pins, the real build commands, the capability spike (SPEC Phase 0) and the measurements
taken on 2026-12-12. Decisions and their reasons are in [`DECISIONS.md`](DECISIONS.md).

## 1. Pins and provenance

| Item | Pin |
| --- | --- |
| Base image | `ubuntu@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd` (Ubuntu 26.04.1 LTS, linux/amd64) |
| Distribution packages | Ubuntu snapshot `20261211T000000Z`: `python3=3.14.3-0ubuntu2` (Python 3.14.4); `ca-certificates=20261130ubuntu0.26.04.1` comes from the base image's archive configuration, since it is needed to reach the snapshot over HTTPS |
| mcpp | 2026.12.12.1, tag `v2026.12.12.1` = commit `15e1dba5b2feea7477b7eb17349422f1e2f2194a`; asset `mcpp-2026.12.12.1-linux-x86_64.tar.gz`, SHA-256 `35f5da6b7f630fa97ab9fb71fff5e55c3b3c5edc322225b7b9d2ecc5f7b6ff8d` (source tarball `098e33575f1105f392e37740d06a4353cc12a760eaca8cfd21c7823894121f8f`) |
| Provider | xlings 2026.12.5.3, bundled with mcpp |
| Compiler | `gcc@16.2.0`, `g++ (xlings-fromsource) 16.2.0`, target `x86_64-linux-gnu`, configured `--enable-languages=c,c++ --disable-multilib --disable-lto --enable-threads=posix --enable-libsanitizer` |
| Companions (managed) | glibc 2.44.3, binutils 2.47, linux-headers 6.18.64, gcc-runtime 15.1.0, gcc-specs-config 0.0.1, ninja 1.13.2-mcpp.1, patchelf 0.19.3 (and 0.18.0) |
| Language mode | `standard = "c++26"` → `-std=c++26`; `tests/fuzz.cpp` asserts `__cplusplus > 202302L` |
| Baseline image | same base and snapshot, `g++-15 (Ubuntu 15.2.0-16ubuntu1) 15.2.0`, GNU Make 4.4.1 |
| Docker (this host) | Docker 29.10.2, linux/amd64, kernel 7.0.0-48-generic |

The mcpp checksum is the one upstream publishes in `SHA256SUMS` next to the asset; it was
verified independently before use and is enforced by `ADD --checksum` in the `Dockerfile`.
Upstream publishes no signature, so the checksum detects corruption or substitution after
publication, not a compromised release. mcpp's installer script (`install.sh`) was reviewed
and is not used: it would edit shell startup files, and its "latest" default floats.

`mcpp toolchain install gcc 16.2.0` downloads the payloads through xlings from the package
index; the index snapshot is whatever it served at provisioning time. The image ID records the
outcome (`docker image inspect`), and every run records it in `results.json`. Rebuilding the
image later may receive a newer packaging revision of the same versions; `verify` re-checks
behaviour, not bytes.

## 2. Build commands (inside the container)

`scripts/task.py` copies the inputs from the read-only checkout to `/tmp/work` and runs

```sh
mcpp build --profile portable -v --message-format json   # or native, diag
```

with `MCPP_OFFLINE=1 MCPP_NO_AUTO_INSTALL=1`. The JSON result names the artifacts and the
compile database; the verbose log holds every compile and link command. Recorded in each run
(`logs/build-info-<profile>.json`). Effective words for `src/main.cpp` (portable):

```text
g++ -std=c++26 -fmodules -O2 -ffunction-sections -fdata-sections -fPIC
    -isystem<linux-headers> --sysroot=<mcpp subos> -B<binutils>
    -fopenmp -Wall -Wextra -march=x86-64 -D__MCPP_TARGET_LINUX__=1 -c src/main.cpp
```

Link (`tc`): `g++ @bin/tc.rsp -o bin/tc --sysroot=… -Wl,--dynamic-linker=<glibc>/ld-linux-x86-64.so.2
-L<glibc> -Wl,-rpath,<glibc> -L<gcc>/lib64 -Wl,-rpath,<gcc>/lib64 -B<binutils> -specs=… -fopenmp
-Wl,-rpath,<subos>/lib -Wl,--disable-new-dtags`. The diagnostic profile adds
`-O1 -g -gz=zlib -fsanitize=address,undefined -fno-sanitize-recover=all` to every unit
(including the `std` module) and the sanitizer flags to both links.

Runtime libraries of `tc` (from `ldd`): `libstdc++.so.6`, `libgomp.so.1`, `libgcc_s.so.1` from
the managed GCC's `lib64`; `libm`, `libc` and the loader from the managed glibc; in `diag`
also `libasan.so.8` and `libubsan.so.1` from the managed GCC.

## 3. Capability spike

Run in disposable containers from the pinned image, with minimal projects, before migrating.
The probes that matter for the repository are re-run by `./scripts/cetc.sh verify`.

| Capability | Result |
| --- | --- |
| Named module interface + implementation unit + importing executable | pass |
| `import std;`, standard types across module boundaries | pass (`std` BMI from mcpp's per-configuration cache) |
| Mixing `#include <cstdio>` in a global module fragment / non-module TU with `import std` | pass |
| `-fopenmp` compile and link, `omp.h` in a global module fragment, `reduction`, `atomic`, `std::atomic` | pass; a 4-thread region reports 4 threads |
| Two executables sharing modules | pass (`tc`, `fuzz`; each module compiled once) |
| `-O2` release and `-O1 -g` ASan/UBSan diagnostic, sanitizer flags at link time | pass; ASan reports a heap overflow, LSan a leak, under `--cap-drop ALL` |
| `-static-libstdc++` (mcpp default) with ASan | warning: 780 duplicated libstdc++ symbols; resolved with `cxx_runtime = "toolchain-coupled"` |
| Incremental rebuild | implementation edit recompiles 1 unit; interface edit recompiles all importers |
| Clean offline rebuild, read-only root-owned home, `--network none` | pass for warmed configurations; a configuration whose `std` BMI is not cached fails with `lock-unavailable` (no download) |
| `-march=native` profile | reuses the warmed `std` BMI (`-march` is not a dialect flag) |
| `compile_commands.json` | generated per configuration; exported by `./scripts/cetc.sh build` |
| Runtime library resolution | managed glibc, libstdc++, libgomp; no host library |
| Static reflection (P2996) across modules, annotations (P3394), `define_static_array`, expansion statements (P1306) | pass with `-freflection` (a dialect flag mcpp applies to the `std` module too); an annotation value must not point at a string literal (use `std::define_static_string`); a `template for` range needs `static constexpr` storage |
| Contracts (`-fcontracts`) in one TU | `pre`, `contract_assert` enforced (default semantic `enforce`, independent of `NDEBUG`); link needs `-lstdc++exp` |
| `contract_assert` in a module implementation unit | enforced |
| `pre`/`post` on a declaration in a module interface | **not enforced**: lost in the BMI; repeating it on the definition is rejected ("declaration adds contracts"); `-fcontracts-client-check=all` does not help; an `inline` function with a contract in an interface fails to link (`__tu_has_violation`) |
| ThreadSanitizer with OpenMP | false race reports on correctly synchronized code, nondeterministic detection of a real race (see section 6); not used |
| Compile-time comparison of another unit's function address under `-fsanitize=undefined` | not a constant expression (`-fno-delete-null-pointer-checks`); see DECISIONS D4 |

The `verify` probe (`tests/probes/cxx26`) asserts: reflection over another module's
annotated declarations works, `contract_assert` aborts with a violation report, and records
whether an interface precondition is enforced (currently `false`).

## 4. Correctness evidence

Baseline (unmodified commit `9aa18d7`, Ubuntu GCC 15.2.0, C++23, `ARCH=x86-64`, offline in
the baseline image): `make benchmark` passed — fuzz, 10 fixtures × 35 algorithms × {1, 4}
threads, RMAT 6/8/10 with 9,100 / 39,602 / 187,855 triangles — and the ASan/UBSan fuzz build
passed. Its 13 graph SHA-256 values equal those in
`benchmark/results/macos-x86_64/results.json`; `benchmark/run.py` now requires them at seed 0.

Migrated (`./scripts/cetc.sh verify`, mcpp + GCC 16.2.0, C++26 modules):

| Step | Result |
| --- | --- |
| isolation | CapEff 0, NoNewPrivs 1, non-root UID, root FS, `/usr`, mcpp home and `/src` read-only, only `/out` writable, only `lo`, outbound connect fails, no compiler on `PATH`, `MCPP_OFFLINE=1`, no Docker socket |
| test | fuzz pass (4 observed OpenMP threads); 10 fixtures × 35 algorithms × {1, 4} threads; RMAT 6/8/10 × 34 algorithms with the expected counts and baseline graph hashes; 39/39 regressions |
| sanitize | ASan+UBSan on all 8 units and both links; the same checks pass with no sanitizer report |
| rebuild | cold: 7 project units; implementation edit: `cetc.kernels.cpp` only; interface edit (`cetc.graph`): all 7; fuzz passes after each |
| probe | as in section 3 |
| benchmark | default reproduction passes; six kernels timed |
| historical | `benchmark/results/macos-x86_64/` unchanged |

## 5. Performance

Two kinds of measurement are kept apart: the scientific reproduction (the default benchmark,
whose counts are the correctness gate) and the migration-overhead analysis below.

### 5.1 Controlled attribution (managed GCC 16.2.0)

`./scripts/cetc.sh attribution --runs 7 --cpuset 0-15`, on this host: Intel Core i9-13900K
(CPUs 0–15 are the eight P-cores with SMT; 16–31 are E-cores), Linux 7.0.0-48, Docker 29.10.2,
`powersave` governor, desktop not otherwise idle. The cpuset is a container setting applied
equally to every configuration so that threads do not migrate between P- and E-cores; it is
not part of the default reproduction, which keeps no pinning. Each round runs all four
configurations in one container, in rotated order; each run is a full default suite
(4 threads, 10 repetitions, RMAT 6/8/10, seed 0) and passed all correctness checks (28/28).

- **A**: reference commit `9aa18d7`, its own `benchmark/run.py`, managed `g++` with
  `-std=c++23 -O2 -march=x86-64 -fopenmp -Wall -Wextra` plus mcpp's sysroot/linker words.
- **B**: as A with `-std=c++26`. **B+**: B plus `-ffunction-sections -fdata-sections -fPIC`,
  the code-generation flags mcpp adds to every unit.
- **C**: this tree, `mcpp build --profile portable`, `benchmark/run.py`.

Median of the seven per-run means in milliseconds, with (min–max) across runs; ratios of
medians, omitted where a median is below 100 µs (a few quanta of the six-decimal output):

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

**Reading.** No stable kernel regresses by more than 10% (the diagnostic threshold). C/B+, the
effect of the module migration alone, lies between 0.98 and 1.07 on the measurable rows, and
every C median falls inside the B+ min–max range; C/A, the whole change at fixed compiler, lies
between 0.85 and 1.03. The largest C/B+ values (1.06–1.07 for `cetc-seq-s` and `cetc-seq-sr` on
RMAT 10) come with C maxima of 1.1–1.2 ms against medians of 0.74 ms, that is, single slow
runs on a shared desktop, not a shift of the distribution. No investigation beyond this was
warranted; the source change that could plausibly matter — exported kernels losing `inline`
and calling one another across the module's own entry points — shows no measurable effect.
These are small inputs (sub-millisecond to 7 ms), so differences of a few percent are within
the noise of this setup; the result is "no detectable overhead", not a speedup.

### 5.2 GCC 15 baseline (separate reference)

One unpinned default run of the unmodified commit with Ubuntu GCC 15.2.0 in the baseline image
(`ARCH=x86-64`) on the same host, before the migration, RMAT 10 means: `fh` 0.497 ms,
`cetc-seq` 6.381 ms, `cetc-seq-fe` 0.572 ms, `cetc-seq-s` 1.060 ms, `cetc-seq-sr` 1.069 ms,
`cetc-sm` 1.307 ms. It differs in compiler, standard library and C library from every
configuration above and was not interleaved with them, so it is not a controlled comparison;
an unpinned single run of the migrated build on the same day gave RMAT 10 means of 1.1–2.3×
and RMAT 8 means of 0.3–1.1× the baseline's, depending on which cores the threads landed on,
which is why 5.1 uses a fixed cpuset.

### 5.3 Not measured

- Larger optional suites (RMAT 12/13) were not run.
- No measurement on other hardware; hosted-CI timings are illustrative only.
- Raw evidence of 5.1 (28 `results.json`/`timings.csv`/`evidence.zip`, `plan.json`,
  `summary.json`) is in the run's `out/attribution/<time>/` directory, which is not committed.

## 6. Known limitations

- Contracts on module-interface declarations are not enforced by GCC 16.2.0 (section 3).
- The GCC payload is configured `--disable-lto`; no LTO is used anyway.
- mcpp adds `-ffunction-sections -fdata-sections -fPIC` to every unit; it has no switch to
  drop them per profile. Their effect is measured (B+ in section 5).
- The `import std` caches are warmed for the manifests present at provisioning time; a change
  to `mcpp.toml` or the probe manifest requires `./scripts/cetc.sh provision` again (the wrapper
  detects this through the image label).
- `fuzz` draws graphs with `std::mt19937_64` and libstdc++'s distributions; the sequence is not
  guaranteed identical across standard libraries (correctness is checked against the brute
  reference either way).
- TSan is not run. The managed GCC ships `libtsan`, but its `libgomp` is not instrumented:
  OpenMP barriers, the thread pool's fork/join and team hand-off go through futexes and atomics
  inside libgomp that TSan does not observe, so it misses the happens-before edges OpenMP
  guarantees. Measured with `-O1 -g -fopenmp -fsanitize=thread`: a correctly synchronized
  program (writes in one `omp for`, reads of other threads' elements in the next, `omp single`,
  `omp atomic`, reads after the parallel region) produced false "data race" reports at the reads
  after the implicit barrier, the atomic update and the read after the join, in some of 10 runs
  but not all; a genuine race was reported in 1 of 10 runs. A clean TSan result would therefore
  prove nothing, and every real kernel would drown in false reports. Usable TSan for OpenMP
  needs a libgomp built against pthread primitives TSan intercepts (or instrumented), or LLVM's
  libomp with Archer; neither is in the pinned toolchain.
- Only linux/amd64 is supported. Docker Desktop on macOS gives virtualized Linux timings;
  emulated amd64 on ARM is for correctness only.
