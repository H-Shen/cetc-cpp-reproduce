// stderr is a macro, which `import std` does not provide.
#include <cstdio>

import std;
import cetc.graph;
import cetc.kernels;
import cetc.parallel;
import cetc.registry;

// The build must really be in C++26 mode, not a C++23 fallback.
static_assert(__cplusplus > 202302L, "expected a C++26 language mode");

struct Function {
    std::string_view name;
    std::uint64_t (*run)(Graph const&);
};

// Every registered algorithm, in registry order.
static constexpr auto kAll = [] {
    using cetc::registry::kAlgorithms;
    std::array<Function, std::size(kAlgorithms)> all{};
    for (std::size_t i = 0; i < all.size(); ++i) all[i] = {kAlgorithms[i].name, kAlgorithms[i].fn};
    return all;
}();

// The registered algorithm with this ID; an unknown ID does not compile.
static consteval Function registered(std::string_view id) {
    auto const& e = cetc::registry::find(id);
    return {e.name, e.fn};
}

// The large-branch subset is chosen here by ID; the kernels come from the registry.
static constexpr Function kLarge[] = {
    registered("cetc-seq-fe"),
    registered("cetc-seq-sr"),
    registered("cetc-sm"),
    registered("ir"),
    registered("et"),
    registered("etd"),
    registered("etp"),
    registered("etdp"),
    registered("la"),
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

static bool check(Graph const& g, std::uint64_t expected,
                  std::span<const Function> functions, std::string_view label) {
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

// Distinct threads that one fan-out over the worker pool actually runs on.
static std::size_t observed_threads() {
    std::vector<std::thread::id> ids(cetc::par::threads());
    cetc::par::run_on_workers([&](unsigned worker) { ids[worker] = std::this_thread::get_id(); });
    std::ranges::sort(ids);
    return static_cast<std::size_t>(std::ranges::distance(ids.begin(), std::ranges::unique(ids).begin()));
}

// The first `count` edges of a dense random edge list on n vertices.
static Graph truncated_random_graph(std::mt19937_64& rng, std::uint32_t n, double probability,
                                    std::size_t count) {
    std::bernoulli_distribution present(probability);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    for (std::uint32_t u = 0; u < n; ++u)
        for (std::uint32_t v = u + 1; v < n; ++v)
            if (present(rng)) edges.emplace_back(u, v);
    if (edges.size() > count) edges.resize(count);
    return build_graph(n, std::move(edges));
}

int main() {
    cetc::par::set_threads(4);

    // The four-worker configuration must really run on four distinct threads.
    const std::size_t threads = observed_threads();
    std::printf("observed worker threads: %zu\n", threads);
    if (threads != 4) {
        std::fprintf(stderr, "the worker pool ran on %zu threads, expected 4\n", threads);
        return 1;
    }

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

    // FE cutoff boundary (C uses `< 100,000` CSR entries): exactly at the cutoff with c < 0.7
    // takes the CETC branch; two entries (one edge) below it takes Forward-Hashed.
    const std::size_t cutoff_edges = cetc::kAuthorAdjacencyCutoff / 2;
    for (const std::size_t edges : {cutoff_edges, cutoff_edges - 1}) {
        Graph boundary = truncated_random_graph(rng, 480, 0.5, edges);
        const bool at_cutoff = boundary.col.size() == cetc::kAuthorAdjacencyCutoff;
        const bool below_cutoff = boundary.col.size() == cetc::kAuthorAdjacencyCutoff - 2;
        if (!(edges == cutoff_edges ? at_cutoff : below_cutoff) ||
            cetc::covering_ratio(boundary, cetc::bfs_levels(boundary)) >= cetc::kThreshold) {
            std::fputs("FE boundary graph: unexpected size or covering ratio\n", stderr);
            return 1;
        }
        if (!check(boundary, reference(boundary), kLarge, "FE cutoff boundary graph")) return 1;
    }

    std::puts("PASS deterministic fuzz and large-branch checks");
    return 0;
}
