#include "algorithms.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

#include <omp.h>

struct Function {
    std::string_view name;
    std::uint64_t (*run)(Graph const&);
};

static constexpr Function kAll[] = {
    {"triples", &cetc::triples},
    {"ir", &cetc::tree_listing},
    {"vertex", &cetc::vertex_iterator},
    {"w", &cetc::wedge},
    {"wd", &cetc::wedge_do},
    {"em", &cetc::edge_iterator},
    {"emd", &cetc::edge_iterator_do},
    {"eb", &cetc::edge_iterator_binarysearch},
    {"ebd", &cetc::edge_iterator_binarysearch_do},
    {"et", &cetc::edge_iterator_partition},
    {"etd", &cetc::edge_iterator_partition_do},
    {"eh", &cetc::edge_iterator_hash},
    {"ehd", &cetc::edge_iterator_hash_do},
    {"f", &cetc::forward},
    {"fh", &cetc::forward_hashed},
    {"fhd", &cetc::forward_hashed_degree},
    {"ts", &cetc::davis},
    {"la", &cetc::low},
    {"cetc-seq", &cetc::cetc_seq},
    {"cetc-seq-d", &cetc::cetc_seq_d},
    {"cetc-seq-fe", &cetc::cetc_seq_fe},
    {"cetc-seq-s", &cetc::cetc_seq_s},
    {"cetc-seq-sd", &cetc::cetc_seq_sd},
    {"cetc-seq-sr", &cetc::cetc_seq_sr},
    {"wp", &cetc::wedge_par},
    {"wdp", &cetc::wedge_do_par},
    {"emp", &cetc::edge_iterator_mergepath_par},
    {"emdp", &cetc::edge_iterator_mergepath_do_par},
    {"ebp", &cetc::edge_iterator_binarysearch_par},
    {"ebdp", &cetc::edge_iterator_binarysearch_do_par},
    {"etp", &cetc::edge_iterator_partition_par},
    {"etdp", &cetc::edge_iterator_partition_do_par},
    {"ehp", &cetc::edge_iterator_hash_par},
    {"ehdp", &cetc::edge_iterator_hash_do_par},
    {"cetc-sm", &cetc::cetc_sm},
};

static constexpr Function kLarge[] = {
    {"cetc-seq-fe", &cetc::cetc_seq_fe},
    {"cetc-seq-sr", &cetc::cetc_seq_sr},
    {"cetc-sm", &cetc::cetc_sm},
    {"ir", &cetc::tree_listing},
    {"et", &cetc::edge_iterator_partition},
    {"etd", &cetc::edge_iterator_partition_do},
    {"etp", &cetc::edge_iterator_partition_par},
    {"etdp", &cetc::edge_iterator_partition_do_par},
    {"la", &cetc::low},
};

static std::uint64_t reference(Graph const& g) {
    std::uint64_t count = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v)
                for (std::uint32_t w : g.neighbors(v))
                    if (v < w && g.has_edge(u, w)) ++count;
    return count;
}

template <std::size_t N>
static bool check(Graph const& g, std::uint64_t expected,
                  Function const (&functions)[N], std::string_view label) {
    for (auto const& function : functions) {
        const std::uint64_t actual = function.run(g);
        if (actual != expected) {
            std::fprintf(stderr, "%.*s: %.*s returned %llu, expected %llu\n",
                         static_cast<int>(label.size()), label.data(),
                         static_cast<int>(function.name.size()), function.name.data(),
                         static_cast<unsigned long long>(actual),
                         static_cast<unsigned long long>(expected));
            return false;
        }
    }
    return true;
}

static Graph random_graph(std::mt19937_64& rng, std::uint32_t n, double probability) {
    std::bernoulli_distribution present(probability);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    for (std::uint32_t u = 0; u < n; ++u)
        for (std::uint32_t v = u + 1; v < n; ++v)
            if (present(rng)) edges.emplace_back(u, v);
    return build_graph(n, std::move(edges));
}

static Graph complete_graph(std::uint32_t n) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    edges.reserve(static_cast<std::size_t>(n) * (n - 1) / 2);
    for (std::uint32_t u = 0; u < n; ++u)
        for (std::uint32_t v = u + 1; v < n; ++v) edges.emplace_back(u, v);
    return build_graph(n, std::move(edges));
}

int main() {
    omp_set_dynamic(0);
    omp_set_num_threads(4);

    std::mt19937_64 rng(0xC37C2025);
    constexpr std::array probabilities{0.0, 0.02, 0.1, 0.3, 0.7, 1.0};
    std::uniform_int_distribution<std::uint32_t> small_size(0, 36);
    for (std::size_t trial = 0; trial < 48; ++trial) {
        Graph g = random_graph(rng, small_size(rng), probabilities[trial % probabilities.size()]);
        if (!check(g, reference(g), kAll, "small random graph")) return 1;
    }

    for (std::size_t trial = 0; trial < 24; ++trial) {
        const std::uint32_t n = 64 + static_cast<std::uint32_t>(trial % 3) * 32;
        Graph g = random_graph(rng, n, probabilities[1 + trial % 4]);
        if (!check(g, reference(g), kLarge, "medium random graph")) return 1;
    }

    // K330 has >= 100,000 CSR entries in G0 for several levels, so SR recurses and compacts.
    Graph recursive = complete_graph(330);
    const std::uint64_t complete_count = 330ULL * 329ULL * 328ULL / 6ULL;
    if (cetc::cetc_seq_sr(recursive) != complete_count) {
        std::fputs("large complete graph: recursive SR mismatch\n", stderr);
        return 1;
    }

    // Large enough for the C cutoff with c < 0.7, so FE takes its CETC branch.
    Graph dense = random_graph(rng, 480, 0.5);
    if (dense.col.size() < cetc::kAuthorAdjacencyCutoff ||
        cetc::covering_ratio(dense, cetc::bfs_levels(dense)) >= cetc::kThreshold) {
        std::fputs("dense random graph: FE CETC branch not reached\n", stderr);
        return 1;
    }
    if (!check(dense, reference(dense), kLarge, "dense random graph")) return 1;

    std::puts("PASS deterministic fuzz and large-branch checks");
    return 0;
}
