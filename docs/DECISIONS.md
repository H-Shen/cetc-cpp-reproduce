# Decisions

Short records of the choices made in the C++26/mcpp migration (see `SPEC.md`). Each states
the decision, the reason, and what was measured or observed. Exact versions and the
capability evidence are in [`toolchain.md`](toolchain.md).

## D1. mcpp replaces the Makefile and the runner's direct compiler calls

**Decision.** `mcpp.toml` describes the two programs (`tc`, `fuzz`), their shared named
modules and three profiles; mcpp resolves the managed GCC 16.2.0, scans module dependencies,
builds, links and writes `compile_commands.json`. `benchmark/run.py` no longer compiles: it
receives the exact binaries mcpp produced (`--binary`, `--fuzz-binary`) and the build record
`scripts/task.py` wrote. The Makefile is removed; the original recipe is still reproducible
from the pinned commit with `./scripts/cetc.sh baseline`.

**Why.** One build description, a toolchain the project pins rather than whatever the host
has, and a runner that cannot pick a stale binary or a different compiler.

**Not needed.** `build.mcpp`: the manifest expresses both targets, the flags and the profiles.
`mcpp.lock`: the project has no package dependencies, and mcpp writes no lock record for a
toolchain pinned to a full version (`gcc@16.2.0`), so no lockfile is generated and none is
committed.

**Flags mcpp adds.** Every unit is compiled with `-fmodules -ffunction-sections
-fdata-sections -fPIC` and mcpp's hermetic sysroot words; these are recorded in each run's
`build-info-*.json`. The attribution runs (D7) isolate their effect (configuration B+).

## D2. Module boundaries

```text
main ──> cetc.io ──> cetc.graph
  ├────> cetc.registry ──> cetc.kernels ──> cetc.graph
  └────> cetc.graph, cetc.kernels   (validate_graph, bfs_levels, covering_ratio, forward_hashed)
fuzz ──> cetc.registry, cetc.graph, cetc.kernels
```

- `cetc.graph` (`src/cetc.graph.cppm`): `Graph`, `build_graph`, `validate_graph`, unchanged.
  The three accessors are declared `inline` explicitly: member functions defined in a class
  attached to a named module are not implicitly inline, and the kernels in another unit call
  them in their inner loops.
- `cetc.io`: exports only `read_matrix_market`.
- `cetc.kernels`: the interface (`.cppm`) declares the 35 entry points, `bfs_levels`,
  `covering_ratio` and the two FE/SR constants; the implementation unit (`.cpp`) holds the
  reference header's bodies, pragmas and types unchanged, with every private helper in the
  same translation unit as the kernels that call it. The helpers keep `inline`; only the
  exported entry points lose it, since their declarations belong to the interface.
- `cetc.registry`: the single algorithm table (D4).
- Consumers import the module that defines a name rather than a re-export (mcpp's
  convention); no module re-exports another.
- `<cstdio>`, `<cstdlib>` and `<omp.h>` are included in a global module fragment or in the
  non-module programs, for `stderr`, `EXIT_FAILURE` and OpenMP calls: `import std` provides no
  macros, and OpenMP is not part of the standard library. The kernels need no `omp.h`; their
  pragmas need only `-fopenmp`.

## D3. OpenMP and runtime libraries preserved

All kernels keep their pragmas, dynamic schedules, reductions, BFS frontier logic and
thread-local scratch storage. `-fopenmp` reaches every unit and every link. `libgomp`,
`libstdc++`, `libgcc_s` and glibc resolve from the managed toolchain's own directories
(`ldd` output is recorded per build). `cxx_runtime = "toolchain-coupled"` links libstdc++ as a
shared library, as the reference build did; mcpp's default (`-static-libstdc++`) leaves 780
libstdc++ symbols defined twice in the ASan build, where `libasan.so` loads the shared
libstdc++. The fuzz test asserts that a four-thread parallel region really runs four threads.

## D4. Registry: constexpr/consteval and a concept, not reflection

**Decision.** `cetc.registry` holds one `constexpr` table of `{ID, paper label, parallel,
kernel}` in the original order. Entries are made by `entry<kernel>(id, label, parallel)`: the
kernel is a function *reference* template argument constrained by the `kernel_function`
concept (exact signature `std::uint64_t(Graph const&)`), so a registered pointer is non-null by
construction. `static_assert`s check 35 entries, 24 sequential then 11 parallel, distinct
non-empty IDs, each paper algorithm 1–14 exactly once, `triples` first and opt-in, and
`cetc-sm` last. The fuzz test's large-branch subset lists IDs; `registry::find` resolves them
at compile time (an unknown ID does not compile), so the subset cannot drift from the table.

**Why not compare function pointers at compile time.** Under
`-fno-delete-null-pointer-checks`, which `-fsanitize=undefined` implies, GCC 16 does not treat
a comparison involving the address of a function defined in another unit as a constant
expression (both `== nullptr` and `!=` between two such functions). The first registry
version did this and failed only in the diagnostic profile; the reference-based construction
needs no comparison.

**Reflection, probed and not adopted.** GCC 16.2.0 handles P2996 reflection, P3394 annotations
and P1306 expansion statements across a module boundary (`tests/probes/cxx26`). It was not
adopted for the registry because: IDs and order must remain explicit, so the table would still
list every kernel and only the labels would move into annotations, which does not reduce
duplication; `-freflection` is a graph-wide dialect flag that changes the `std` module and
every unit of the measured build, which would confound the B-vs-C attribution (D7); and the
plain table is simpler to read and check.

## D5. Contracts: not used in production code

GCC 16.2.0 (`-fcontracts`) enforces `contract_assert` inside a module implementation unit,
but a `pre`/`post` on a function declared in a module interface is lost in the BMI: the
out-of-contract call is not checked, repeating the contract on the definition is rejected
("declaration adds contracts"), and an `inline` function with a contract in an interface
fails to link (`__tu_has_violation`). Contracts also need `libstdc++exp`. The established
invariants in this code are either validated at runtime on untrusted input (Matrix Market
parsing, `validate_graph`, outside timing) or sit in kernels, where the specification forbids
new checking cost. No contract is added; the probe re-checks this behaviour on every `verify`.

## D6. `std::expected`, Ranges, SIMD, executors

The parser keeps its `fprintf` + `exit` error handling, which defines the CLI's observable
messages and status; converting it to `std::expected` would change structure without changing
behaviour. Existing ranges/spans stay. `std::simd`, `std::execution` and coroutines are not
used: the reproduction's scheduling model is OpenMP.

## D7. Performance attribution

`./scripts/cetc.sh attribution` runs, in one container and interleaved with rotating order, the
reference commit's own runner with the managed GCC 16.2.0 in C++23 (A) and C++26 (B), B with
mcpp's default code-generation flags (B+), and the migrated module build (C), all with
`-O2 -march=x86-64 -fopenmp`. It reports the median of per-run means with min/max and the
ratios B/A, C/B+ and C/A, omitting ratios whose medians are below 100 µs. Results and their
limits are in `toolchain.md`. The GCC 15 baseline is a separate reference, not a controlled
comparison.

## D8. Docker isolation

- Host prerequisites: Docker, a checkout, a POSIX shell. `scripts/cetc.sh` installs nothing and
  edits no host configuration.
- `provision` is the only networked step. It builds the image from a digest-pinned Ubuntu
  26.04 base, packages from the Ubuntu snapshot of 2026-12-11, and the mcpp release asset
  checked against its published SHA-256; mcpp then downloads GCC 16.2.0 and its companions and
  the image build warms the `import std` caches for every profile.
- Every other command runs `docker run --rm --network none --cap-drop ALL --security-opt
  no-new-privileges --read-only` as the invoking UID/GID, with a private `/tmp` tmpfs, the
  needed checkout paths mounted read-only, and one fresh output directory mounted writable.
  mcpp runs with `MCPP_OFFLINE=1` and `MCPP_NO_AUTO_INSTALL=1`; its home is root-owned and
  read-only, so a cache miss fails (`lock-unavailable`) instead of downloading. `verify`
  checks these properties from inside the container.
- Sources are copied into the tmpfs and built there; every command builds fresh, so no stale
  binary is reused. Docker-managed disk space (the images, about 1.3 GB for the mcpp image)
  and `out/` are the only persistent writes; `clean` removes them selectively and never prunes.

## D9. Reproducibility of results

Each run records schema version 2 metadata: Git commit, tree and dirty flag (passed from the
host; the `.git` directory is not mounted), a manifest hash and per-file hashes of every input
by relative path, binary hashes, mcpp version, compiler identity and configuration, every
unit's flags and both link lines, runtime libraries, image ID and base, OS, CPU model and
flags, logical and affinity CPU counts, cgroup limits, observed OpenMP threads, and the timing
methodology. The runner checks the exact canonical ID order, labels and parallel flags
independently of the C++ registry, the generated graphs' SHA-256 against the baseline at
seed 0, and the paper's RMAT counts. Output directories must be new; the historical directory
is refused by both the wrapper and the runner.

## D10. No license file

This is a research reproduction, not a product, so it carries no license file; one is added
only if the original authors ask for it. The README cites the paper and names the authors'
public C code as the reference for implementation details. mcpp and GCC are used as tools
inside the image and are not redistributed by the repository.
