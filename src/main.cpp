// Bader et al., Cover Edge-Based Novel Triangle Counting (Algorithms 2025, 18, 685).
// Paper algorithms 1-14 and comparison variants; parallel kernels run on C++26 senders (stdexec).

// stdout, stderr and EXIT_* are macros, which `import std` does not provide.
#include <cstdio>
#include <cstdlib>

import std;
import cetc.graph;
import cetc.io;
import cetc.kernels;
import cetc.parallel;
import cetc.registry;

// Benchmark driver

using cetc::registry::Entry;
using cetc::registry::kAlgorithms;

static void usage() {
    std::printf("usage: tc -f <graph.mtx> [options]\n");
    std::printf("  -f <file>   input graph in Matrix Market coordinate format\n");
    std::printf("  -a <name>   run only this algorithm (default: all but Alg 1)\n");
    std::printf("  -l <n>      timing repetitions, must be >= 1 (default 10)\n");
    std::printf("  -t <n>      worker threads, must be >= 1 (default: all)\n");
    std::printf("  --triples   also run Alg 1 (O(n^3)); '-a triples' runs it too\n");
    std::printf("\n");
    std::printf("exit status: 0 if every run of every algorithm matched the reference\n");
    std::printf("count, 1 on a bad argument, unreadable input, or any mismatch.\n");
    std::printf("\n");
    std::printf("algorithms:\n");
    for (auto const& e : kAlgorithms)
        std::printf("  %-14.*s %-7.*s %s\n", static_cast<int>(e.name.size()), e.name.data(),
                    static_cast<int>(e.alg.size()), e.alg.data(),
                    e.parallel ? "parallel" : "sequential");
}

// Reject partial or non-positive numeric arguments.
static int parse_positive(std::string_view text, std::string_view flag) {
    int value = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end || value < 1) {
        std::fprintf(stderr, "error: %.*s needs a positive integer, got '%.*s'\n",
                     static_cast<int>(flag.size()), flag.data(),
                     static_cast<int>(text.size()), text.data());
        std::exit(EXIT_FAILURE);
    }
    return value;
}

int main(const int argc, char** argv) {
    std::string file, only;
    int loops = 10, threads = 0;
    bool want_triples = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %.*s needs an argument\n",
                             static_cast<int>(a.size()), a.data());
                std::exit(EXIT_FAILURE);
            }
            return argv[++i];
        };
        if (a == "-f") file = next();
        else if (a == "-a") only = next();
        else if (a == "-l") loops = parse_positive(next(), "-l");
        else if (a == "-t") threads = parse_positive(next(), "-t");
        else if (a == "--triples") want_triples = true;
        else if (a == "-h" || a == "--help") { usage(); return EXIT_SUCCESS; }
        else {
            std::fprintf(stderr, "error: unknown argument '%.*s'\n",
                         static_cast<int>(a.size()), a.data());
            usage();
            return EXIT_FAILURE;
        }
    }
    if (file.empty()) {
        std::fprintf(stderr, "error: no input graph (-f)\n");
        usage();
        return EXIT_FAILURE;
    }
    if (!only.empty() &&
        std::ranges::none_of(kAlgorithms, [&](Entry const& e) { return e.name == only; })) {
        std::fprintf(stderr, "error: unknown algorithm '%s'\n", only.c_str());
        usage();
        return EXIT_FAILURE;
    }
    cetc::par::set_threads(threads > 0 ? static_cast<unsigned>(threads) : 0);

    Graph g = read_matrix_market(file);
    validate_graph(g);
    auto level = cetc::bfs_levels(g);

    std::printf("graph:   %s\n", file.c_str());
    std::printf("n:       %u\n", g.n);
    std::printf("m:       %llu\n", static_cast<unsigned long long>(g.num_edges()));
    std::printf("c:       %.1f%%\n", 100.0 * cetc::covering_ratio(g, level));
    std::printf("threads: %u\n", cetc::par::threads());
    std::printf("loops:   %d\n", loops);
    std::printf("ref:     forward-hash (Alg 6)\n");
    std::printf("\n");
    std::printf("%-14s %-7s %-5s %14s %12s\n", "algorithm", "paper", "par", "triangles",
                "seconds");

    const std::uint64_t reference = cetc::forward_hashed(g);
    int failures = 0;

    for (auto const& e : kAlgorithms) {
        if (!only.empty() && only != e.name) continue;
        if (e.name == cetc::registry::kOptIn && !want_triples && only.empty()) continue;

        std::uint64_t count = 0;
        std::uint64_t bad_value = 0;
        int bad_run = -1;
        double total = 0.0;
        for (int i = 0; i < loops; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            count = e.fn(g);
            const auto t1 = std::chrono::steady_clock::now();
            total += std::chrono::duration<double>(t1 - t0).count();
            if (count != reference && bad_run < 0) {  // check every run, report the first
                bad_run = i + 1;
                bad_value = count;
            }
        }
        if (bad_run >= 0) ++failures;
        std::printf("%-14.*s %-7.*s %-5s %14llu %12.6f", static_cast<int>(e.name.size()),
                    e.name.data(), static_cast<int>(e.alg.size()), e.alg.data(),
                    e.parallel ? "yes" : "no", static_cast<unsigned long long>(count),
                    total / loops);
        if (bad_run >= 0)
            std::printf("   <-- MISMATCH on run %d: %llu != %llu", bad_run,
                        static_cast<unsigned long long>(bad_value),
                        static_cast<unsigned long long>(reference));
        std::printf("\n");
    }

    if (failures > 0) {
        std::fprintf(stderr, "error: %d algorithm(s) disagreed with the reference count %llu\n",
                     failures, static_cast<unsigned long long>(reference));
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
