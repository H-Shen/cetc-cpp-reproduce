# Reproducing the Benchmark

Run the benchmark from this directory using a POSIX-compatible shell. The following commands use Ubuntu 26.04 LTS as an example:

```sh
sudo apt-get update
sudo apt-get install -y g++-15 make python3
make benchmark CXX=g++-15 ARCH=x86-64
```

If your system provides a different versioned `g++`, replace `g++-15` accordingly.

The project is built with C++23, `-O2`, and OpenMP. By default, the build also uses `-march=native`; specifying `ARCH` overrides this behavior.

The default benchmark run:

- builds and runs `fuzz.cpp`, which checks every algorithm on seeded random graphs and exercises the large-graph branches of CETC-Seq-FE and CETC-Seq-SR;
- checks all 35 algorithms on 10 small graphs using 1 and 4 threads, with 2 repetitions per configuration;
- checks 34 algorithms (all but Triples) on the paper's RMAT graphs at scales 6, 8, and 10, then times six selected kernels with 10 repetitions; and
- independently verifies all triangle counts using a bitset-based reference counter.

Results are written to `benchmark/results/latest/`, which is not tracked by git:

- `results.json` — run status, benchmark settings, and file hashes;
- `timings.csv` — mean execution times in seconds;
- `evidence.zip` — input graphs and execution logs.

Temporary files are removed automatically after the run. The committed macOS x86-64 results in `benchmark/results/macos-x86_64/` were produced with `make benchmark RESULTS=benchmark/results/macos-x86_64` using Homebrew GCC 16.

RMAT graphs come from a port of the authors' `create_graph_RMAT` (`graph.c`) that emulates glibc `rand()`. `SEED` acts like `srand`; the default `SEED=0` behaves like glibc's default seed, which the authors' unseeded C code uses, so every platform rebuilds the paper's RMAT instances. Their triangle counts and covering ratios match Table 1 of the paper for scales 6 through 13. The expected triangle counts are:

- scale 6: **9,100**
- scale 8: **39,602**
- scale 10: **187,855**

Reported timings include BFS preprocessing and algorithm-specific allocations, but exclude graph loading and reference-count computation. No separate warm-up phase or CPU pinning is used.

Benchmark parameters can be changed through Make variables. For example:

```sh
make benchmark CXX=g++-15 ARCH=x86-64 THREADS=4 LOOPS=20 SCALES="6 8 10" SEED=0
```

Where the paper's pseudocode and the authors' public C code differ, this implementation follows the C code, which the paper cites as its complete source code:

- **CETC-Seq-FE** (`tc_bader_hybrid`) uses Forward-Hashed, not Forward, when the graph has fewer than 100,000 CSR adjacency entries or a covering ratio above 0.7.
- **CETC-Seq-SR** (`tc_bader_recursive`) recurses while the horizontal subgraph has at least 100,000 CSR adjacency entries, after removing vertices without horizontal edges; otherwise it uses Forward-Hashed.
- Binary-search and hash intersections use the shorter adjacency list in both serial and parallel variants, and parallel kernels schedule vertices dynamically.

To run a custom Matrix Market graph:

```sh
make CXX=g++-15 ARCH=x86-64
.build/tc -f graph.mtx -a cetc-seq-s -t 4 -l 10
make clean
```