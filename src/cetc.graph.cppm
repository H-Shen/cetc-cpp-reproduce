// Undirected CSR graph: construction and invariant validation.
module;
// stderr and EXIT_FAILURE are macros, which a named module cannot export.
#include <cstdio>
#include <cstdlib>
export module cetc.graph;
import std;

// Undirected CSR with sorted adjacency lists storing both directions.

export struct Graph {
    std::uint32_t n = 0;
    // Offsets need 64 bits to index 2m adjacency entries.
    std::vector<std::uint64_t> row;  // size n + 1
    std::vector<std::uint32_t> col;  // size 2m

    // In-class definitions attached to a named module are not implicitly inline; these are
    // declared inline so importing kernels can inline them as they did from the header.
    [[nodiscard]] inline std::uint64_t num_edges() const noexcept {
        return static_cast<std::uint64_t>(col.size() / 2);
    }
    [[nodiscard]] inline std::span<const std::uint32_t> neighbors(std::uint32_t v) const noexcept {
        return {col.data() + row[v], col.data() + row[v + 1]};
    }
    [[nodiscard]] inline bool has_edge(std::uint32_t u, std::uint32_t v) const noexcept {
        return std::ranges::binary_search(neighbors(u), v);
    }
};

// Build CSR from a list of undirected edges; drops self-loops and duplicates.
export Graph build_graph(std::uint32_t n, std::vector<std::pair<std::uint32_t, std::uint32_t>> edges) {
    Graph g;
    g.n = n;

    for (auto& [a, b] : edges)
        if (a > b) std::swap(a, b);
    std::ranges::sort(edges);
    auto dup = std::ranges::unique(edges);
    edges.erase(dup.begin(), dup.end());
    std::erase_if(edges, [](auto const& e) { return e.first == e.second; });

    g.row.assign(static_cast<std::size_t>(n) + 1, 0);  // Widen before adding 1.
    for (auto const& [a, b] : edges) {
        ++g.row[a + 1];
        ++g.row[b + 1];
    }
    // The loop counter must not wrap at UINT32_MAX.
    for (std::uint64_t i = 1; i <= n; ++i) g.row[i] += g.row[i - 1];

    g.col.resize(2 * edges.size());
    std::vector<std::uint64_t> pos(g.row.begin(), g.row.end() - 1);
    for (auto const& [a, b] : edges) {
        g.col[pos[a]++] = b;
        g.col[pos[b]++] = a;
    }
    for (std::uint32_t v = 0; v < n; ++v)
        std::ranges::sort(std::span{g.col.data() + g.row[v], g.col.data() + g.row[v + 1]});
    return g;
}

// Validate the shared CSR once, outside timing.
export void validate_graph(Graph const& g) {
    auto fail = [](std::string_view what) {
        std::fprintf(stderr, "error: internal graph invariant violated: %.*s\n",
                     static_cast<int>(what.size()), what.data());
        std::exit(EXIT_FAILURE);
    };

    // Check offsets before row contents, then symmetry, to avoid invalid reads.
    if (g.row.size() != static_cast<std::size_t>(g.n) + 1) fail("row size != n + 1");
    if (g.row.front() != 0) fail("row[0] != 0");
    for (std::uint64_t i = 1; i <= g.n; ++i)
        if (g.row[i - 1] > g.row[i]) fail("row offsets are not monotonic");
    if (g.row.back() != g.col.size()) fail("row[n] != col.size()");
    if (g.col.size() % 2 != 0) fail("odd number of adjacency entries");

    for (std::uint32_t v = 0; v < g.n; ++v) {
        const auto nb = g.neighbors(v);
        for (std::size_t i = 0; i < nb.size(); ++i) {
            if (nb[i] >= g.n) fail("neighbor id out of range");
            if (nb[i] == v) fail("self-loop");
            if (i > 0 && nb[i] <= nb[i - 1]) fail("adjacency list not strictly increasing");
        }
    }

    for (std::uint32_t v = 0; v < g.n; ++v)
        for (std::uint32_t w : g.neighbors(v))
            if (!g.has_edge(w, v)) fail("adjacency is not symmetric");
}
