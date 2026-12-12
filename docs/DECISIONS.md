# Decisions

Short records of the choices in the C++26 migration ([`SPEC.md`](SPEC.md)): the decision, the
reason, and what was measured. Versions and evidence are in [`toolchain.md`](toolchain.md).

## D1. mcpp replaces the Makefile and the runner's compiler calls

`mcpp.toml` describes the two programs (`tc`, `fuzz`), their shared named modules and three
profiles; mcpp resolves the managed GCC 16.2.0, scans module dependencies, builds, links and
writes `compile_commands.json`. `benchmark/run.py` no longer compiles: it runs the binaries
mcpp produced and reads the build record `scripts/task.py` wrote, so it cannot pick a stale
binary or another compiler. The original recipe still runs from the pinned commit with
`./scripts/cetc.sh baseline`.

No `build.mcpp` (the manifest expresses everything) and no `mcpp.lock`: the project has no mcpp
package dependencies, and a toolchain pinned to a full version writes no lock record. mcpp adds
`-fmodules -ffunction-sections -fdata-sections -fPIC` to every unit; a controlled comparison
showed no significant effect (toolchain.md §5.1).

## D2. Module boundaries

```text
main ──> cetc.io ──> cetc.graph
  ├────> cetc.registry ──> cetc.kernels ──> cetc.graph, cetc.parallel
  └────> cetc.graph, cetc.kernels, cetc.parallel
fuzz ──> cetc.registry, cetc.graph, cetc.kernels, cetc.parallel
```

- `cetc.graph`: `Graph`, `build_graph`, `validate_graph`, unchanged. The three accessors are
  `inline` explicitly: in-class member definitions in a named module are not implicitly inline,
  and the kernels call them in their inner loops.
- `cetc.io`: exports only `read_matrix_market`.
- `cetc.kernels`: the interface declares the 35 entry points, `bfs_levels`, `covering_ratio`
  and the FE/SR constants; the implementation unit holds the reference bodies, with every
  private helper beside the kernels that call it.
- `cetc.parallel`: the worker pool (D3). Its interface is non-template and type-erased
  (`std::function_ref`), so stdexec's headers stay in its implementation unit.
- `cetc.registry`: the algorithm table (D4).
- Consumers import the module that defines a name; no module re-exports another. `<cstdio>` and
  `<cstdlib>` are included where `stderr` or `EXIT_FAILURE` are used: `import std` has no macros.

## D3. C++26 senders (stdexec) replace OpenMP

**Decision.** The parallel kernels run on `std::execution`-style senders: `cetc.parallel` holds
one stdexec `static_thread_pool` sized by `-t` (default: the CPUs in the process's affinity
mask, as OpenMP did) and fans out with `schedule(pool) | bulk(par, workers, f)` and
`sync_wait`, one bulk index per worker. On top of that, `cetc.kernels` replaces each
`#pragma omp parallel [for] schedule(dynamic[, 64]) reduction(+)` with:

- `claim_chunks`: workers claim chunks of iterations from one atomic counter, which is what
  OpenMP's dynamic schedule does (chunk 1 for the kernels, 64 for the BFS frontier);
- `parallel_reduce`: per-worker scratch (the hash arrays) and per-worker partial sums on
  separate cache lines, added after the join.

Loop bodies are unchanged except that each iteration returns its count instead of adding to a
reduction variable. The parallel regions contain no barriers, so a worker that is scheduled
late delays completion but cannot deadlock. The pool is created by `set_threads` before any
timing, so thread start-up is outside the measured region (with OpenMP it fell into the first
repetition of the first parallel kernel). `OMP_NUM_THREADS` no longer has any effect.

**Why stdexec.** GCC 16.2's libstdc++ does not implement P2300 (`__cpp_lib_senders` is
undefined; `<execution>` has only the C++17 parallel algorithms). stdexec is the reference
implementation; its `stdexec::` names mirror `std::execution`. `static_thread_pool` is a stdexec
extension: C++26's `parallel_scheduler` offers no control of the thread count, which the CLI's
`-t` and the four-thread checks need.

**Pinning.** stdexec is header-only and not an mcpp package (it has no `mcpp.toml`), so the
image downloads a fixed upstream commit, checks its SHA-256 and puts its headers on the include
path. The release tag v0.11.0 cannot be used: with `-fmodules`, which mcpp passes to every unit,
GCC 16.2 crashes on it (toolchain.md §3). Upstream `main` at `225947df` compiles.

**Checks.** The fuzz test asserts that a four-worker fan-out runs on four distinct threads; the
runner validates all 11 parallel kernels at 1 and 4 threads; ASan/UBSan cover
`cetc.parallel.cpp` and stdexec's inlined code.

## D4. Registry: constexpr table and a concept

`cetc.registry` holds one `constexpr` table of `{ID, paper label, parallel, kernel}` in the
original order. Entries are made by `entry<kernel>(id, label, parallel)`, whose function
*reference* template argument is constrained by the `kernel_function` concept, so a registered
pointer is non-null by construction. `static_assert`s check the shape (35 entries, 11
parallel, `triples` first); `benchmark/run.py` checks every ID, label and flag against its own
independent table. The fuzz test resolves its large-branch subset by ID with the consteval
`registry::find`, so an unknown ID does not compile.

Comparing function addresses at compile time was tried first and dropped: under
`-fno-delete-null-pointer-checks`, which `-fsanitize=undefined` implies, GCC 16 does not treat
a comparison with another unit's function address as a constant expression.

## D5. Reflection and contracts: probed, not used

Both were probed during the migration (toolchain.md §3). Reflection (P2996, P3394 annotations,
P1306 expansion statements) works across modules, but the table must list every kernel and
its order explicitly anyway, and `-freflection` is a dialect flag that changes the `std` module
and every unit. Contracts: `contract_assert` is enforced, but `pre`/`post` declared in a module
interface are not enforced by GCC 16.2, and the kernels must not gain checking cost. The parser
keeps its `fprintf` + `exit` error handling, which defines the CLI's observable behaviour.

## D6. Docker isolation

- Host prerequisites: Docker, a checkout, a POSIX shell. `scripts/cetc.sh` installs nothing.
- `provision` is the only networked step: a digest-pinned Ubuntu 26.04 base, packages from the
  Ubuntu snapshot of 2026-12-11, the mcpp release asset and the stdexec archive checked against
  SHA-256; mcpp then downloads GCC 16.2.0 and the image warms the `import std` caches.
- Every other command runs `docker run --rm --network none --cap-drop ALL --security-opt
  no-new-privileges --read-only` as the invoking UID/GID, with a private `/tmp`, the needed
  checkout paths read-only and one fresh output directory writable. mcpp runs offline with a
  root-owned read-only home, so a cache miss fails instead of downloading. `verify` checks the
  confinement from inside.
- Every command builds fresh in the tmpfs. The images and `out/` are the only persistent
  writes; `clean` removes them selectively and never prunes.

## D7. Reproducibility of results

Each run records Git commit, tree and dirty flag, hashes of every input and binary, mcpp and
compiler identity, every unit's flags and both link lines, runtime libraries, image ID, OS, CPU,
affinity and cgroup limits, observed worker threads and the timing methodology. The runner
checks the canonical algorithm table, the generated graphs' SHA-256 against the baseline at
seed 0 and the paper's RMAT counts. Output directories must be new; the historical directory is
refused by both the wrapper and the runner.

## D8. No license file

This is a research reproduction, not a product: no license file unless the original authors
ask for one. The README cites the paper and names the authors' public C code as the reference
for implementation details. mcpp, GCC and stdexec are used inside the image and are not
redistributed by the repository.
