# CETC C++ Reproduction — C++26 / mcpp Migration Specification

**Status:** Implementation specification (not an implementation or benchmark claim)  
**Repository:** https://github.com/H-Shen/cetc-cpp-reproduce  
**Reference snapshot:** `main` commit `9aa18d70691d4684a9ca7f700ca0634328b9139e` (tree `ae0d3f54e18bb4e34639365f434775dfe302f5a3`)  
**Date:** 2026-12-12  
**Audience:** Coding agent and repository maintainer

## Amendments (2026-12-12, after the migration)

The migration below was completed first as specified (mcpp, modules, OpenMP preserved). The
maintainer then made it a C++26 feature experiment; these amendments supersede every clause
of this document that conflicts with them:

1. **C++26 senders replace OpenMP.** The parallel kernels run on `std::execution`-style senders
   from stdexec (the P2300 reference implementation, pinned by commit and checksum), because GCC
   16.2's libstdc++ does not provide `std::execution` senders. Dynamic scheduling (chunk 1; 64
   for the BFS frontier), per-worker scratch and reduction semantics, loop bodies and work
   partitioning stay as in the reference. Every clause below that requires OpenMP, `-fopenmp`,
   `omp.h`, libgomp or "observed OpenMP threads" now means the stdexec worker pool and its
   observed worker threads. stdexec is the one permitted new dependency, recorded with its
   license (Apache-2.0 with LLVM exception).
2. **One-time tooling removed.** The capability probes (§3 step 5), the incremental-rebuild
   check and the controlled attribution runs (§10) were run once; their results are kept in
   `docs/toolchain.md`, and the tooling that produced them is no longer part of `verify`.

## 1. Objective

Modernize the existing paper-reproduction repository into a small, genuinely module-first C++26 engineering example, using mcpp as its integrated build, toolchain and package manager. Make the complete workflow reproducible inside Docker without installing development tools on the host. Preserve its scientific purpose: reproducing Cover Edge-Based Novel Triangle Counting (Bader et al.) faithfully, rather than creating a different triangle-counting system.

The target is a working, tested implementation, not a showcase of every proposed C++ feature. The agent MUST implement the changes, run the validation commands, preserve evidence and report blockers. Do not declare success based on source inspection alone.

Normative terms MUST, SHOULD and MAY denote requirements, preferences and optional work, respectively.

## 2. Existing baseline and protected behavior

The reference tree contains `graph.hpp`, `io.hpp`, `algorithms.hpp`, `main.cpp`, `fuzz.cpp`, `Makefile`, `benchmark/run.py`, `.github/workflows/benchmark.yml`, and historical macOS x86-64 results. The current native build uses C++23, `-O2`, OpenMP and GCC 15 on Linux / GCC 16 in the documented macOS setup. The Python runner currently invokes the compiler directly, runs deterministic fuzz checks, generates Matrix Market fixtures and RMAT graphs, computes independent Python bitset triangle counts, and records results and logs.

The following MUST remain unchanged unless a separately documented and independently tested correctness fix is necessary:

- All 35 algorithm IDs, their paper labels, sequential/parallel classifications and mathematical behavior. The CLI default still runs 34 algorithms, excluding `triples`.
- Undirected CSR representation: 32-bit vertex IDs and 64-bit offsets; both directions; sorted, unique adjacency lists; no self-loops. Preserve graph normalization and invariant validation.
- Parallel kernels' dynamic vertex scheduling, reduction semantics, BFS frontier behavior, and thread-local scratch storage (now on C++26 senders; see Amendment 1). Do not change algorithm work partitioning just to use a new language facility.
- CETC-FE cutoff of 100,000 CSR adjacency entries and covering-ratio threshold 0.7; CETC-SR cutoff and compaction behavior. Preserve exact comparison operators and branch ordering from the source, not an approximation from this spec.
- Matrix Market input semantics, CLI switches `-f`, `-a`, `-t`, `-l`, `--triples`, `-h`/`--help`, defaults, error status and existing human-readable output. Keep the existing benchmark parser compatible.
- RMAT generation, glibc PRNG emulation, seed semantics, graph serialization order, independent reference implementation, timing boundaries, repetitions and historical evidence.
- Timing includes algorithm-specific allocation and BFS preprocessing; excludes loading, validation and reference counting. Do not add warmup or pinning to the default reproduction protocol.

At seed 0, RMAT scales 6, 8 and 10 MUST yield 9,100; 39,602; and 187,855 triangles respectively. Record baseline and migrated graph SHA-256 values and require equality for identical inputs. Never overwrite `benchmark/results/macos-x86_64/` or reinterpret those results as C++26/container measurements.

## 3. Architecture decisions

| Area | Required decision |
| --- | --- |
| Language | C++26-first (`-std=c++26` or compiler-supported equivalent); pin exact compiler and verify effective mode |
| Build | mcpp-first; `mcpp.toml` plus `build.mcpp` only when required by the documented build API |
| Toolchain | mcpp-managed GCC 16.2.0 as the initial candidate for Linux x86-64 GNU; verify availability and OpenMP support, pin the actual working patch version |
| Dependency management | mcpp registry and generated `mcpp.lock`; no Conan, vcpkg, Xmake or new CMake dependency graph |
| Standard library | Named modules and `import std;` where supported; no external utility library by default |
| Parallel execution | C++26 senders via stdexec (Amendment 1); preserve paper-reproduction semantics |
| Optimization | `-O2`; portable x86-64 profile by default; native profile explicitly opt-in |
| Tests | Existing deterministic C++ fuzz executable and Python independent oracle; sanitizers; small targeted regression tests |
| Automation | Docker-first, POSIX shell entry point, Python standard library only, GitHub Actions uses same container workflow |
| Scope | CPU-only; no new GUI, server, CUDA, distributed runtime or benchmark framework |

mcpp is a toolchain manager, not a new C++ compiler. Use the compiler it resolves rather than choosing an unrelated host compiler. No new runtime dependency other than the standard C++ and OpenMP runtime required by the implementation. The mcpp manifest's TOML and lockfile are intentional exceptions to any general JSON-only preference; do not introduce other configuration formats unnecessarily.

## 4. Phase 0 — Baseline and capability spike (blocking)

1. Record the starting Git commit, worktree status and existing tool versions. Preserve uncommitted user changes. Work on a dedicated branch; never force-push or rewrite existing history.
2. Run the unmodified benchmark in an isolated baseline image using the existing Makefile/GCC 15/C++23 recipe with `ARCH=x86-64` (as in the existing CI), so the baseline is comparable with the portable profile; the Makefile default `ARCH=native` is not used for the baseline. Save baseline outputs outside tracked historical results. Run the existing ASan/UBSan fuzz check.
3. Read the mcpp docs and agent usage guidance at the exact release/commit to be installed. Inspect `mcpp --help`, relevant subcommand help, manifest schema, profile handling, build API and output layout. Do not invent options or assume a command from an older release still works.
4. Select a concrete released mcpp version, installer/asset checksum (or pinned source revision plus verifiable build), Linux GNU target and exact managed GCC version. Record the resolved version and artifact provenance. Candidate GCC version: 16.2.0. No floating `latest`, unpinned index or unrecorded fallback compiler in the final build.
5. Within a disposable container, create a minimal proof project that tests:
   - a named module interface, implementation unit and importing executable;
   - `import std;`, standard-library types across module boundaries and incremental rebuild;
   - compile and link with `-fopenmp`, `omp.h` in a global module fragment or isolated implementation, actual multi-thread execution, reduction and atomic operations;
   - two executable targets (CLI and deterministic fuzz) sharing modules;
   - `-O2` release and `-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all` diagnostic build, including sanitizer flags at link time;
   - a small C++26 compile-time reflection example and contract example, using the selected compiler's actual feature flags and supported syntax;
   - clean and offline rebuild after provisioning, correct runtime-library resolution, and `compile_commands.json` generation if supported.
6. Save the commands, stdout/stderr, flags, exact compiler identity, pass/fail and feature support in `docs/toolchain.md`. Treat the feature examples as probes, not new repository subsystems. If mcpp cannot build/link working module-based OpenMP code, try a documented mcpp build rule or a supported alternative managed compiler. Do not silently drop OpenMP, change semantics, use host GCC, or replace mcpp with another build system. If no route works, stop the primary migration and document a reproducible minimal blocker; keep baseline working.

The implementation cannot rely on C++26 being fully standardized or fully supported. Check feature support by compiling/running the actual code, not just checking the standard flag.

## 5. Phase 1 — Module-first source migration

Target layout (adjust file extensions and target arrangement only as required by the pinned mcpp version):

```text
cetc-cpp-reproduce/
├── mcpp.toml
├── mcpp.lock
├── build.mcpp                 # only if needed
├── Dockerfile
├── .dockerignore
├── .gitignore
├── README.md
├── src/
│   ├── cetc.graph.cppm
│   ├── cetc.io.cppm
│   ├── cetc.kernels.cppm
│   ├── cetc.kernels.cpp       # implementation; split by concern if useful
│   ├── cetc.registry.cppm
│   └── main.cpp
├── tests/
│   └── fuzz.cpp
├── benchmark/
│   ├── run.py
│   └── results/
│       └── macos-x86_64/     # immutable historical evidence
├── scripts/
│   └── cetc                  # Docker-only host-facing POSIX shell CLI
├── docs/
│   ├── toolchain.md
│   └── DECISIONS.md
└── .github/workflows/benchmark.yml
```

Module dependency graph (arrows mean imports):

```text
main ──> cetc.io ──> cetc.graph
  ├────> cetc.registry ──> cetc.kernels ──> cetc.graph
  └────> cetc.graph / cetc.kernels (validate_graph, bfs_levels, covering_ratio, forward_hashed reference)
fuzz ──> cetc.registry
  └────> cetc.graph / cetc.kernels (build_graph, cutoff/threshold constants, targeted tests)
```

`main` and `fuzz` use graph and kernel APIs directly, not only through the registry. Either import those modules explicitly or re-export them deliberately with `export import`; record the choice in `docs/DECISIONS.md`.

- `cetc.graph`: migrate `Graph`, CSR construction and validation from `graph.hpp`. Preserve representation and public behavior. Do not replace CSR with an object-heavy graph or introduce generic graph concepts without a real second implementation.
- `cetc.io`: migrate Matrix Market parsing from `io.hpp`. Export only the required graph-loading API; keep parser details private. Explicitly import `cetc.graph` where needed.
- `cetc.kernels`: migrate `algorithms.hpp`. Export the 35 algorithm entry points and only helper functions/constants needed by the CLI or targeted fuzz tests (e.g. BFS and covering ratio). Preserve exact function bodies initially, including OpenMP pragmas and types. Helpers not required by consumers stay private. Do not gratuitously split the existing ~770-line implementation into dozens of modules.
- `cetc.registry`: centralize the duplicated CLI `kAlgorithms` and fuzz `kAll` tables into one compile-time registry of IDs, paper labels, parallel flags and typed function pointers. Fuzz's distinct large-branch subset remains explicit and checked against the canonical registry. Preserve original ordering and selection behavior.
- `src/main.cpp`: import named modules; keep CLI parsing, reporting and timing orchestration here. Do not move unrelated behavior into the kernel layer.
- `tests/fuzz.cpp`: import the same modules and registry, preserving its independently implemented triangle reference and deterministic random tests.

Use `import std;` in module units and consumers if the capability spike succeeds. `omp.h` remains a conventional header because OpenMP is not provided by the C++ standard module; use a global module fragment where appropriate. Never include one module interface as a header. Be deliberate about export reachability, template definitions, linkage and ownership of definitions. Check clean builds and edits to imported units. Moving inline definitions out of headers may change inlining/optimization; measure that effect instead of adding LTO or attributes to compensate silently. Kernels are invoked through registry function pointers, so cross-module inlining of entry points is irrelevant; what matters is keeping hot helpers (intersections, BFS, hashing) in the same translation unit as, or reachable for inlining by, the kernels that use them.

Remove the original header-centric primary path only after parity tests pass. Use Git history or a pinned baseline checkout for the original implementation; do not maintain two diverging algorithm source trees. If a Makefile is retained for convenience, it may only delegate to the Docker/mcpp workflow; it is not a second native build system.

## 6. Phase 2 — C++26 features with a purpose

| Feature | Application and acceptance |
| --- | --- |
| Modules / `import std` | Primary architecture; real named module dependency graph, not header units masquerading as migration. `import std` is required when supported by the selected toolchain; otherwise document the exact failure and keep necessary standard headers localized. |
| `constexpr` / `consteval` | Canonical registry generation and compile-time validation. Enforce exactly 35 distinct, nonempty IDs; expected sequential/parallel counts; non-null function pointers; existing paper labels and stable order. |
| Concepts | Use a constrained callable signature for registry construction if it reduces ambiguity. Do not template the entire graph/kernel architecture merely to demonstrate Concepts. |
| Static reflection / expansion statements | Prefer a narrow, meaningful C++26 experiment in registry generation or validation. If supported, use reflection to eliminate real metadata duplication, e.g. derive descriptor construction/checks from explicit annotated/declared metadata. Preserve CLI IDs and order explicitly; do not derive public IDs from C++ spelling. Compare against a straightforward constexpr table. Adopt only if it simplifies production code and the compiler handles it with modules. |
| Contracts | Use selectively for established internal invariants, if supported. Never replace runtime validation of untrusted input, errors or independent correctness checks with contracts. No side-effecting predicates. Do not insert new checking costs into the measured kernel path or change release behavior silently. |
| `std::expected` | Optional for parsing/error boundaries if it improves structure without changing observable CLI behavior. Not a mandatory rewrite of working code. |
| Ranges / spans / RAII | Keep existing useful standard-library facilities. Avoid extra allocation or unnecessary transformations in kernels. |
| `std::execution` | Used for the parallel kernels (Amendment 1), keeping the reference scheduling model: dynamic chunks, per-worker scratch, reductions. |
| `std::simd`, coroutines | Not used in the default reproduction implementation. |
| C++29 proposals, profiles, experimental unsafe features | Out of scope. |

If reflection/contracts fail or add complexity without benefit, retain a simple C++26 module implementation and document why. Do not fabricate support or create dummy production code just to check a feature box. A separate experimental kernel with SIMD or sender/receiver execution would be a future study with its own methodology and labels, not part of this migration.

## 7. Phase 3 — mcpp build and dependency management

- Use the pinned release's documented `mcpp.toml` schema. Define the CLI executable `tc`, the deterministic `fuzz` executable and their shared named modules using actual supported target/workspace facilities. If the release cannot express this directly, use documented `build.mcpp` facilities or workspace members, without duplicating the kernel source.
- Pin the selected managed compiler, GNU target, C++ mode and relevant compilation/link flags. Enable OpenMP for every applicable module, executable and link action; verify the runtime comes from the matching managed environment. Do not mix incompatible host and managed libstdc++/libgomp or BMI artifacts.
- Provide release-portable (`-O2`, `-march=x86-64` on x86-64), release-native (`-O2`, `-march=native`, only explicit opt-in on compatible native hardware), and diagnostic (`-O1 -g`, ASan/UBSan) configurations. Distinct build directories/cache keys are mandatory. Do not use `-Ofast`, `-ffast-math`, automatic LTO, PGO or architecture-specific instructions in the portable configuration.
- Build through mcpp, including dependency resolution and link steps. A custom mcpp rule must be documented if needed; no hidden direct compiler fallback in the primary path. Keep `mcpp.lock` when generated and required by the selected version; commit the real generated lockfile, never a hand-written fake. If no external package exists, do not add dependencies simply to force a lockfile; record the toolchain pin separately if necessary.
- mcpp's own bootstrap/registry dependencies are allowed in the isolated environment. No new C++ package by default. If an essential dependency must be added, resolve via mcpp, pin it, record its license (of that dependency) and justification. Python runner continues using only the standard library.
- Add mcpp build/output directories to `.gitignore`. Never commit BMIs, compiler caches, toolchain payloads, compiled executables, generated compile databases or ephemeral build metadata. Cache keys include compiler binary/version, target, flags, module graph, mcpp and relevant inputs. No cache reuse across compilers or incompatible profiles.
- Record actual compiler invocation and linker flags in evidence. Verify dependency scanner, module rebuild and compiler identity instead of assuming a manifest option takes effect.

## 8. Phase 4 — Docker-first, no host pollution

### 8.1 Isolation requirements

The host prerequisites are an existing Docker installation, Git checkout, and a POSIX shell. Docker Compose is not required. Do not install Docker itself, start privileged services or change host settings on the user's behalf. If Docker is unavailable, report the blocker.

All new tooling—including mcpp, xlings if needed, managed GCC/LLVM, Python, sanitizers, optional formatters, debuggers and language servers—MUST run inside a container if technically feasible. No host `sudo`, `apt`, Homebrew, MacPorts, pip/uv installation, PATH change, shell startup edit, symlink into `/usr/local`, package-manager configuration, environment activation, host kernel setting or global Git configuration. Do not uninstall or replace the user's existing tools. Do not invoke an upstream shell installer directly on the host.

- Pin the Linux base image to a verified digest and record architecture. Use Linux/amd64 as the supported primary target; native Linux x86-64 is the reference performance environment. The current macOS Intel evidence is historical. Docker Desktop on Intel macOS may run functional tests, but those timings must be identified as virtualized Linux, not native macOS. Emulated amd64 on ARM is correctness-only.
- Build the image with a pinned mcpp release asset or verified source; download first, verify checksum/signature when upstream provides one, review installer behavior and execute only inside the image build. Record if upstream lacks an independent signature; do not pretend a self-computed checksum proves authenticity. Pin resolution inputs and archive provenance for rebuilds.
- Install only essential OS prerequisites (e.g. CA certificates, download/extraction utilities, Python); no separate host or image compiler for the migrated path if mcpp can provision its own. A separately tagged baseline image may contain GCC 15/Make. Package installation with root is permitted during image build only. Use a controlled non-root runtime user and isolated home owned by that user.
- Network access is allowed during explicit image/toolchain provisioning. After provisioning, default build/test/benchmark commands must run with `--network none`, using mcpp offline mode (`--offline` or `MCPP_OFFLINE=1` if supported) and disabled auto-install. Validate the actual offline behavior from a clean project build directory. Cache misses fail explicitly; only explicit provisioning may download more.
- Run containers with `--rm`, `--cap-drop ALL`, `--security-opt no-new-privileges`, no privileged mode, no Docker socket, no host network, no host PID namespace, no host home mount, no SSH/GPG/cloud credentials, no access to unrelated directories. Use `--read-only` root filesystem with explicit writable mounts/tmpfs if compatible. If a particular necessary command needs a writable container layer, use an ephemeral layer and document why. Never relax isolation globally for debugging.
- Default benchmark/check flow mounts the checkout read-only, copies the selected source into disposable container work space, and exposes only a dedicated results directory as writable. Do not mount over the baked toolchain path. Use image-owned provisioned toolchain/cache data or dedicated project-scoped Docker volumes; no bind mount of `~/.mcpp`, `~/.cache`, or the host compiler directories. Ensure output ownership matches the host invoking UID/GID or is otherwise safely writable/removable without sudo. No broad `chmod 777`.
- Create `.dockerignore` to exclude `.git`, `.build`, historical archives and results, local toolchains, caches and secrets from the image context. If build provenance needs Git metadata, pass the commit ID explicitly rather than mounting credentials or the full Git directory. Dirty trees must have a distinct source manifest/hash and be marked dirty.
- The container can still consume Docker-managed disk space and use a project-local output directory. This is permitted and must be documented; do not claim literally zero disk writes to the host. Offer narrowly scoped cleanup, never `docker system prune`, `docker volume prune`, or removal of unrelated user data.

### 8.2 Required host-facing commands

Implement these as the stable repository interface in `scripts/cetc.sh`. The commands below are the required wrapper contract, **not** claims about upstream mcpp subcommand syntax.

```sh
./scripts/cetc.sh provision             # build pinned image and provision toolchain
./scripts/cetc.sh build                 # mcpp release-portable build
./scripts/cetc.sh test                  # deterministic fuzz + independent validation
./scripts/cetc.sh sanitize              # ASan/UBSan with diagnostic profile
./scripts/cetc.sh benchmark             # full existing default reproduction
./scripts/cetc.sh benchmark --threads 4 --loops 20 --scales 6 8 10 --seed 0
./scripts/cetc.sh run -f graph.mtx -a cetc-seq-s -t 4 -l 10
./scripts/cetc.sh verify                # offline full acceptance suite, no provisioning
./scripts/cetc.sh clean                 # remove only this project's generated build/cache data
```

`provision` is explicit and idempotent. `build`, `test`, `sanitize`, `run`, `benchmark` and `verify` fail clearly if the pinned environment is missing; they do not secretly install packages. The wrapper uses safely quoted argument vectors, checks input/output paths, propagates subprocess status, and supports output selection without overwriting historical evidence. `run` mounts only a needed external input file/directory read-only if outside the checkout. Document exact defaults, output locations, offline behavior, and how to remove the project-specific image/volumes explicitly. Do not delete previous results by default in `clean`. Do not use Compose/Kubernetes for a single process workload.

For interactive editing, optional `scripts/cetc.sh dev` MAY expose the project checkout writable (not host home). A containerized mcppls/clangd, `clang-format`, or debugger is optional, not a mandatory installation. Prefer tools already provided by the managed toolchain. Avoid requiring an IDE or editor extension. Any additional profiling privileges require a separate documented opt-in; not needed for acceptance.

## 9. Phase 5 — Benchmark runner integration

Keep Python as the orchestration language; converting it to C++26 would increase scope and reduce independence of the oracle. Update `benchmark/run.py` so the primary runner consumes the exact `tc` and `fuzz` binaries built by mcpp. Use explicit validated binary paths (e.g. `--binary` / `--fuzz-binary`) or a documented build manifest; do not guess paths or select stale builds. The wrapper must build/provide the matching profile before calling the runner. Eliminate direct compiler invocation in the migrated runner path, while the original pinned baseline may use its original runner unchanged.

Preserve `results.json`, `timings.csv`, `evidence.zip`, current CSV column meanings and the established stdout row parser. Keep legacy provenance fields where meaningful and add an explicit schema version or additive metadata for:

- Git commit/tree or source manifest hash, dirty status, hashes of all module units, scripts, mcpp manifest/lock and relevant build definitions; relative paths rather than ambiguous basenames.
- mcpp version, exact managed compiler identity/target, effective flags and link flags, binary hashes, OpenMP runtime/version when available, Python version.
- Container image ID/digest, base digest, OS/architecture, CPU model and available features, logical CPUs, cgroup CPU quota/cpuset and memory limits when available, configured and observed OpenMP thread counts (observed separately from timed kernels).
- Benchmark profile, seed/scales, requested threads and repetitions, timing methodology, source and input hashes, test outcomes and commands. Label native/VM/emulated execution only when known; otherwise record unknown, not a fabricated host identity.

Add build logs, capability-probe results and sanitizer results to the evidence set or separately linked verification artifacts. Save failures with nonzero status and useful logs. The current per-command 120-second subprocess timeout may be too short for sanitizer or containerized first runs; make it configurable or profile-dependent rather than silently removing it, and record the value used. Use distinct fresh output directories for comparisons; never combine baseline and migrated measurements. Guard against overwriting historical directories, partial or stale result reuse, and unsafe output paths. Evidence archive must not contain credentials, host home, absolute sensitive paths or unrelated files. Hashes and logs should describe the actual run, not merely intended configuration.

Improve validation of algorithm identities: compare exact sets against the preserved canonical 35/34 IDs, not only row count and uniqueness. The Python oracle must not obtain expected triangle counts from the migrated C++ registry or its kernels. Continue checking every C++ repetition against the existing reference; Python checks independently on the emitted results. Keep input generation deterministic. Preserve six timed kernel IDs: `fh`, `cetc-seq`, `cetc-seq-fe`, `cetc-seq-s`, `cetc-seq-sr`, `cetc-sm`.

## 10. Phase 6 — Correctness and performance verification

### Required correctness matrix

| Check | Acceptance |
| --- | --- |
| Baseline | Original pinned GCC 15/C++23 benchmark completes; evidence retained separately |
| Registry | Exactly 35 algorithms in original order, 24 sequential and 11 parallel; CLI default exact set of 34 |
| Existing deterministic fuzz | All small/medium tests, K330 recursive SR and dense FE path pass; do not reduce coverage |
| Small graph fixtures | Original 10 graphs; all 35 algorithms, threads 1 and 4, two repetitions per configuration |
| RMAT | Default scales 6/8/10; 34 algorithms, six timed kernels, default ten repetitions; exact expected counts and identical graph SHA-256 |
| Additional branch/edge regressions | Empty/zero-vertex graph, isolated/disconnected vertices, duplicates/self-loops, malformed/overflowing inputs, explicit valid/invalid CLI arguments, threshold/cutoff branch boundaries where practical |
| Multi-thread | Test 1, 2 and 4 threads on suitable fixtures; confirm an actual OpenMP parallel region uses >1 threads in the four-thread check; document limits or fail where the required environment cannot supply the test |
| Sanitizers | ASan and UBSan instrument both module objects and executable; run fuzz plus representative valid/invalid input cases; no sanitizer errors or blanket suppressions |
| Clean rebuild | Cold project build directory with provisioned image, offline, no host compiler or dependency path |
| Incremental rebuild | Change a module implementation/interface in a disposable checkout, rebuild, verify dependencies update and results remain correct |
| Docker | Default run offline, no elevated privileges, no host tool installs, source read-only, only intended output paths writable |
| Historical artifacts | No modified tracked historical results |

TSan is optional and only valid if the chosen OpenMP runtime/toolchain combination is compatible; do not advertise race-freedom based on a sanitizer that cannot observe that runtime. Existing deterministic fuzz is not coverage-guided fuzzing: do not relabel it as libFuzzer. If additional fuzz tooling is justified, contain it in a separate optional diagnostic image.

### Performance protocol

Separate scientific replication from migration-overhead analysis. Run on the same native Linux x86-64 hardware, same container runtime settings, compiler version, runtime, optimization flags, graph hashes, thread settings, timing boundaries and comparable system load. Where possible create these three configurations using the original pinned checkout and the migrated build:

1. A: original header-based C++23 source with managed GCC at the selected version.
2. B: original header-based source with the same managed GCC in C++26 mode.
3. C: migrated named-module C++26 source with that managed GCC.

The existing GCC 15 baseline remains separately identified; it is not a controlled comparison against GCC 16. Use the existing benchmark runner/recipe for the original checkout in an isolated environment, and record exact toolchain/flags. Do not add a second production build system to implement A/B. If A or B cannot compile with matching toolchain settings, report that the controlled attribution is unavailable.

Use the full reproduction as the correctness gate. For overhead analysis, repeat each configuration independently (at least five suite runs when practical), retain raw evidence, report median of per-run means and dispersion (min/max or IQR) for six kernels. Note six-decimal timing quantization for very short kernels; no ratio claims for zero/unreliably small denominators. Optionally run a separately labeled larger-scale suite (e.g. RMAT 12/13) with explicit time/resource limits. Do not silently change default graphs/repetitions or claim those optional experiments were required by the original paper.

Investigate reproducible regressions exceeding 10% in measurable, stable kernels (diagnostic threshold, not a claim of statistical significance). Explain inlining, optimization, allocation or runtime differences with evidence; fix regressions attributable to an unnecessary refactor. Do not promise a speedup merely because modules, GCC 16 or C++26 are newer. CI timing is illustrative; no hard performance gate on shared hosted runners. If performance testing on matched native hardware is unavailable, report correctness success separately from pending performance verification.

## 11. Phase 7 — CI, documentation and delivery

Update `.github/workflows/benchmark.yml` to use the same pinned Docker workflow as local usage: checkout without persisted credentials, provision, offline verification and evidence upload with `if: always()`. Retain minimal `contents: read` permissions; pin third-party Actions to verified SHAs. Do not `sudo apt` install build dependencies on the CI host. Use explicit timeouts adequate for first-time toolchain provisioning (the existing `timeout-minutes: 10` must be raised); do not weaken correctness coverage to meet an old ten-minute deadline. Use distinct artifact names for migrated results and baseline comparison. Do not make pull-request workflows publish images or release packages automatically.

Update README to lead with `./scripts/cetc.sh provision` and `./scripts/cetc.sh benchmark`, then custom graph commands, results/evidence locations and cleanup. Explain paper attribution, scope, preserved implementation choices and the difference between historical native macOS data and new Docker Linux data. Remove outdated direct GCC/Make installation instructions from the primary workflow; baseline instructions may remain under a clearly marked historical section.

Write `docs/DECISIONS.md` with concise records for mcpp vs legacy build, module boundaries, preserved OpenMP, reflection/contracts outcome, Docker isolation and reproducibility. Write `docs/toolchain.md` with exact pinning, real build/profile commands, capability results and known limitations. Keep docs proportionate to this small repository. This repository is a research reproduction, not a product: it carries no license file and none is added unless the original authors require one. Cite the paper and acknowledge the authors' public C code as the reference for implementation details; do not claim permission to redistribute their code.

## 12. Implementation sequence and definition of done

Work in reviewable changes: baseline/capability evidence → isolated mcpp environment → module migration and registry → justified C++26 features → runner integration → CI/docs → final acceptance. Keep algorithm-body changes separate from build/organization changes. Review `git diff` for accidental semantic changes. Do not delete the old path before a working replacement exists.

The agent's final report MUST include:

- Actual changed files and architectural decisions, exact mcpp/compiler/image versions and feature-probe outcomes.
- Commands actually executed and their exit statuses; test totals, expected/actual counts and input hashes; links/paths to generated evidence.
- Release/diagnostic build verification and Docker offline/no-host-install verification.
- Any measured performance comparison, its limitations, and any unavailable native run. No fabricated results, skipped tests represented as passed, or unsupported C++26 features represented as implemented.
- Remaining blockers, deviations from this spec and their rationale. If mandatory capabilities fail, mark migration incomplete and preserve baseline functionality. Do not silently ship a header-only or single-threaded substitute.

Done means the primary interface works from a clean checkout on an already Docker-enabled native Linux x86-64 host, with an explicitly provisioned mcpp-managed toolchain, offline build/test/benchmark, unchanged scientific results, meaningful named modules, passing correctness gates, documented feature limitations and no new host-side developer tooling. Native performance verification is reported independently when unavailable.

## 13. Upstream references (verify at the pinned version)

- Project reference tree: https://github.com/H-Shen/cetc-cpp-reproduce
- Paper: https://arxiv.org/abs/2403.02997
- mcpp: https://github.com/mcpp-community/mcpp
- Releases: https://github.com/mcpp-community/mcpp/releases
- Getting started: https://github.com/mcpp-community/mcpp/blob/main/docs/01-getting-started.md
- Toolchains: https://github.com/mcpp-community/mcpp/blob/main/docs/20-toolchains.md
- mcpp docs index (follow the pinned version's manifest/build/test chapters): https://github.com/mcpp-community/mcpp/tree/main/docs
- mcpp plugins (only if necessary): https://github.com/mcpp-community/mcpp-plugins
- GCC C++ support status: https://gcc.gnu.org/projects/cxx-status.html

The December 2026 mcpp documentation describes an integrated toolchain/package manager, a generated lockfile and offline operation, and lists GCC 16.2.0 as a Linux x86-64 default. These are starting points, not proof of compatibility with this repository. Exact mcpp release, Docker digest and reflection/contracts/OpenMP integration are intentionally resolved in the capability spike rather than guessed here.
