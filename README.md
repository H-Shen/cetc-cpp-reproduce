# Reproducing the Benchmark

This project reproduces the triangle-counting algorithms and selected experimental results of
**[Cover Edge-Based Novel Triangle Counting](https://arxiv.org/abs/2403.02997)** by David A.
Bader et al. (2024). It follows the paper's algorithms and, where the published pseudocode and
the authors' public C code differ, the C code.

The code is a small module-first C++26 project built by [mcpp](https://github.com/mcpp-community/mcpp)
with an mcpp-managed GCC 16.2.0. As a C++26 experiment, the parallel kernels run on
`std::execution` senders ([stdexec](https://github.com/NVIDIA/stdexec), the P2300 reference
implementation) instead of OpenMP, with the same dynamic scheduling and reductions. The whole
workflow runs in Docker: the host needs only Docker, this checkout and a POSIX shell.

## Quick start

```sh
./scripts/cetc.sh provision     # once: build the pinned image (the only step that uses the network)
./scripts/cetc.sh benchmark     # the default reproduction, offline
```

`provision` downloads the digest-pinned Ubuntu base, the mcpp 2026.12.12.1 release and the
GCC 16.2.0 toolchain it manages (about 4 minutes and 1.3 GB of Docker image). Every other
command runs offline in a confined container (no network, no capabilities, read-only root
filesystem, your UID/GID) and fails clearly if the image is missing or out of date.

Benchmark parameters:

```sh
./scripts/cetc.sh benchmark --threads 4 --loops 20 --scales 6 8 10 --seed 0
```

## Commands

| Command | What it does |
| --- | --- |
| `provision [--baseline \| --baseline-only]` | Build the pinned image; `--baseline` also builds the historical GCC 15 image, `--baseline-only` only that one |
| `build [--profile P]` | mcpp build: `portable` (`-O2 -march=x86-64`, default), `native` (`-march=native`, opt-in), `diag` (`-O1 -g`, ASan/UBSan) |
| `test` | Deterministic fuzz, the 10 small fixtures (35 algorithms, 1 and 4 threads), RMAT validation (34 algorithms), 39 CLI/input regressions |
| `sanitize` | The same checks on the ASan/UBSan build |
| `benchmark [options]` | The default reproduction (below) |
| `run [tc arguments]` | Build, then run `tc` on your own graph |
| `verify` | Offline acceptance suite: isolation, test, sanitize, benchmark, historical results |
| `baseline` | The unmodified reference commit with its own Makefile, runner and GCC 15 |
| `clean [--results] [--images]` | Remove `out/build`; optionally all results and this project's images |

`./scripts/cetc.sh --help` lists every option.

## Running on custom graphs

```sh
./scripts/cetc.sh run -f graph.mtx -a cetc-seq-s -t 4 -l 10
```

The input file (Matrix Market coordinate format) is mounted read-only into the container;
nothing else of the host is shared. `run -h` prints `tc`'s options and the algorithm list.

## Benchmark coverage

1. **Fuzz testing:** `tests/fuzz.cpp` validates every algorithm on seeded random graphs and
   exercises the large-graph paths of CETC-Seq-FE and CETC-Seq-SR (including a K330 graph that
   makes SR recurse and graphs on both sides of the FE cutoff), and checks that four workers
   really run on four threads.
2. **Small-graph validation:** all 35 algorithms on 10 small graphs with 1 and 4 threads, 2
   repetitions per configuration.
3. **RMAT benchmarking:** 34 algorithms (all but Triples) validated on the paper's RMAT graphs
   at scales 6, 8 and 10, then six kernels (`fh`, `cetc-seq`, `cetc-seq-fe`, `cetc-seq-s`,
   `cetc-seq-sr`, `cetc-sm`) timed over 10 repetitions.
4. **Independent verification:** every count is checked against a separate Python bitset
   reference; the runner also checks the exact algorithm IDs, labels and order, the generated
   graphs' SHA-256 and the paper's RMAT counts.

## Results and evidence

Each command writes a new directory under `out/` (ignored by Git) and never overwrites one:

- `out/benchmark/<UTC time>/results.json` — status, configuration, provenance (commit, source
  and binary hashes, compiler, flags, image, CPU, cgroup limits) and every check.
- `timings.csv` — mean seconds per kernel and graph (same columns as before).
- `evidence.zip` — input graphs, every `tc`/`fuzz` log and the mcpp build logs.
- `logs/` — the mcpp build log, its JSON events and the build record.

`out/verify/<UTC time>/summary.txt` lists each acceptance step with its exit status.

The repository also keeps historical results from native macOS x86-64 (Homebrew GCC 16,
C++23, `-march=native`) under `benchmark/results/macos-x86_64/`. They are not overwritten and
are not comparable with the Docker Linux measurements this workflow produces. Timings from
Docker Desktop on macOS are virtualized Linux; emulated amd64 on ARM is suitable for
correctness only.

## RMAT graph reproducibility

RMAT graphs come from a port of the authors' `create_graph_RMAT` (`graph.c`) with an emulation
of glibc `rand()`. `--seed` has `srand()` semantics; the default, 0, reproduces the authors'
unseeded run. The generated graphs reproduce the triangle counts and covering ratios of the
paper's Table 1 for scales 6 to 13. Expected counts for the default scales:

| RMAT scale | Expected triangles |
|---|---:|
| 6 | 9,100 |
| 8 | 39,602 |
| 10 | 187,855 |

## Timing methodology

Times include BFS preprocessing and algorithm-specific allocations and exclude graph loading,
validation and the reference count. There is no warm-up and no CPU pinning, so times depend on
the hardware, compiler, operating system and load; small-scale times are illustrative.

## Implementation notes

Where the paper's pseudocode differs from the authors' C implementation, this project follows
the C implementation, which the paper identifies as its complete source code:

- **CETC-Seq-FE (`tc_bader_hybrid`):** uses Forward-Hashed instead of Forward when the graph
  has fewer than 100,000 CSR adjacency entries or its covering ratio exceeds 0.7.
- **CETC-Seq-SR (`tc_bader_recursive`):** recurses while the horizontal subgraph has at least
  100,000 CSR adjacency entries, after removing vertices with no horizontal edges; otherwise
  it falls back to Forward-Hashed.
- **Intersection kernels:** binary-search and hash intersections operate on the shorter list,
  sequentially and in parallel. Parallel kernels use dynamic vertex scheduling (chunks claimed
  from a shared counter, as OpenMP `schedule(dynamic)` did) on a stdexec thread pool sized by
  `-t`; the pool starts before timing.

## Code layout

| Path | Contents |
| --- | --- |
| `src/cetc.graph.cppm` | Undirected CSR graph (32-bit vertices, 64-bit offsets), construction, validation |
| `src/cetc.io.cppm` | Matrix Market reader |
| `src/cetc.kernels.cppm`, `src/cetc.kernels.cpp` | The 35 algorithms (interface, implementation) |
| `src/cetc.parallel.cppm`, `src/cetc.parallel.cpp` | Worker pool on C++26 senders (stdexec) |
| `src/cetc.registry.cppm` | The canonical algorithm table with compile-time checks |
| `src/main.cpp`, `tests/fuzz.cpp` | The `tc` CLI and the deterministic fuzz test |
| `tests/regress.py` | CLI/input regressions |
| `benchmark/run.py` | Benchmark runner and independent reference |
| `mcpp.toml`, `Dockerfile`, `scripts/` | Build manifest, pinned images, `cetc` CLI and in-container driver |
| `docs/` | [`toolchain.md`](docs/toolchain.md) (pins, capabilities, measurements), [`DECISIONS.md`](docs/DECISIONS.md), [`SPEC.md`](docs/SPEC.md) |

## Cleanup

```sh
./scripts/cetc.sh clean                      # exported builds in out/build
./scripts/cetc.sh clean --results            # all of out/
./scripts/cetc.sh clean --results --images   # also the two project images
```

Nothing else on the host is touched; no Docker volumes are created and nothing is pruned.

## Historical native recipe

Before the migration the project built natively with `make benchmark CXX=g++-15 ARCH=x86-64`
(C++23, `-O2`, OpenMP) from header files. That exact recipe runs, unchanged and offline, from
the pinned reference commit `9aa18d7` in the separate GCC 15 image:

```sh
./scripts/cetc.sh provision --baseline
./scripts/cetc.sh baseline
```

## Attribution

The algorithms are those of Bader et al. (2024); implementation details follow the authors'
public C code. This is a research reproduction, not a product, and has no license file.
