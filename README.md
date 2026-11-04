# Reproducing the Benchmark

This project attempts to reproduce the triangle-counting algorithms and selected experimental results presented in **[Cover Edge-Based Novel Triangle Counting](https://arxiv.org/abs/2403.02997)** by David A. Bader et al. (2024).

The implementation follows the algorithms described in the paper, with additional reference to the authors' publicly available C source code where implementation details differ from the published pseudocode. The benchmark suite is designed to evaluate correctness, reproducibility, and performance across different graph sizes and execution configurations.

## Building and Running

Run the benchmark from this directory using a POSIX-compatible shell. The following commands use Ubuntu 26.04 LTS as an example:

```sh
sudo apt-get update
sudo apt-get install -y g++-15 make python3
make benchmark CXX=g++-15 ARCH=x86-64
```

If your system provides a different version of `g++`, adjust `CXX` accordingly.

The project uses C++23, `-O2`, and OpenMP. By default, the build enables `-march=native` for architecture-specific optimizations. Setting `ARCH` explicitly overrides this default.

## Benchmark Coverage

The default benchmark performs the following steps:

1. **Fuzz testing:** Builds and runs `fuzz.cpp` to validate every algorithm against seeded random graphs, including tests that exercise the large-graph execution paths of CETC-Seq-FE and CETC-Seq-SR.
2. **Small-graph validation:** Tests all 35 algorithms on 10 small graphs using 1 and 4 threads, with 2 repetitions per configuration.
3. **RMAT benchmarking:** Validates 34 algorithms (excluding Triples) on the paper's RMAT graphs at scales 6, 8, and 10, then measures the execution times of six selected kernels over 10 repetitions.
4. **Independent verification:** Cross-checks all triangle counts against a separate bitset-based reference implementation.

## Benchmark Results

Results are saved under `benchmark/results/latest/`, which is excluded from version control:

- `results.json` — execution status, benchmark configuration, and file hashes.
- `timings.csv` — mean execution times in seconds.
- `evidence.zip` — input graphs and execution logs.

Temporary files are automatically removed upon completion.

For reference, the repository also includes benchmark results obtained on macOS x86-64 under `benchmark/results/macos-x86_64/`. These results were generated using Homebrew GCC 16 with:

```sh
make benchmark RESULTS=benchmark/results/macos-x86_64
```

## RMAT Graph Reproducibility

RMAT graphs are generated using a port of the authors' `create_graph_RMAT` function from `graph.c`, with an emulation of glibc's `rand()` implementation to ensure cross-platform reproducibility.

The `SEED` parameter has the same semantics as `srand()`. The default value, `SEED=0`, reproduces the initial random-number sequence used by the authors' unseeded C implementation under glibc.

The generated RMAT graphs reproduce the triangle counts and covering ratios reported in Table 1 of the paper for scales 6 through 13.

The expected triangle counts for the default benchmark scales are:

| RMAT scale | Expected triangles |
|---|---:|
| 6 | 9,100 |
| 8 | 39,602 |
| 10 | 187,855 |

## Timing Methodology

Reported execution times include BFS preprocessing and algorithm-specific memory allocations, but exclude graph loading and reference triangle-count computation.

No separate warm-up phase or CPU affinity configuration is applied. Consequently, execution times may vary depending on the hardware, compiler, operating system, and system load.

Benchmark parameters can be customized through Make variables. For example:

```sh
make benchmark CXX=g++-15 ARCH=x86-64 THREADS=4 LOOPS=20 SCALES="6 8 10" SEED=0
```

## Implementation Notes

Where the paper's pseudocode differs from the authors' publicly available C implementation, this project follows the C implementation, which the paper identifies as its complete source code.

In particular:

- **CETC-Seq-FE (`tc_bader_hybrid`):** Uses Forward-Hashed instead of Forward when the graph has fewer than 100,000 CSR adjacency entries or its covering ratio exceeds 0.7.
- **CETC-Seq-SR (`tc_bader_recursive`):** Continues recursive decomposition while the horizontal subgraph contains at least 100,000 CSR adjacency entries, after vertices with no horizontal edges have been removed. Otherwise, it falls back to Forward-Hashed.
- **Intersection kernels:** Binary-search and hash-based intersections operate on the shorter adjacency list in both sequential and parallel implementations. Parallel kernels use dynamic vertex scheduling.

These details are preserved to maintain consistency with the authors' reference implementation.

## Running on Custom Graphs

To run an algorithm on a custom graph in Matrix Market format:

```sh
make CXX=g++-15 ARCH=x86-64
.build/tc -f graph.mtx -a cetc-seq-s -t 4 -l 10
make clean
```

This builds the executable, runs CETC-Seq-S with 4 threads and 10 repetitions, and removes the build artifacts afterward.
