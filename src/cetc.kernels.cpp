// Implementation of cetc.kernels. Sequential kernels are carried over unchanged from the
// reference header. Parallel kernels keep their loop bodies; their OpenMP regions are replaced by
// the two helpers below, which run on the stdexec worker pool of cetc.parallel.
module cetc.kernels;
import std;
import cetc.graph;
import cetc.parallel;

inline constexpr std::uint32_t kNoLevel = std::numeric_limits<std::uint32_t>::max();

namespace cetc {

// Dynamic scheduling over [0, n): every worker claims `chunk` iterations at a time from one
// shared counter and calls body(i) for each, as OpenMP schedule(dynamic, chunk) does.
template <class Body>
void claim_chunks(std::atomic<std::size_t>& next, std::size_t n, std::size_t chunk, Body&& body) {
    for (;;) {
        const std::size_t begin = next.fetch_add(chunk, std::memory_order_relaxed);
        if (begin >= n) return;
        const std::size_t end = std::min(n, begin + chunk);
        for (std::size_t i = begin; i < end; ++i) body(i);
    }
}

// Sum over i in [0, n) of body(local, i), dynamically scheduled with chunk 1. Each worker owns
// one `local` from make_local() (thread-private scratch) and one partial sum; the partial sums
// are added after the join. Replaces `#pragma omp parallel [for] schedule(dynamic) reduction(+)`.
template <class Acc, class MakeLocal, class Body>
Acc parallel_reduce(std::size_t n, MakeLocal make_local, Body body) {
    struct alignas(64) Slot { Acc value{}; };  // one cache line per worker
    std::vector<Slot> partial(par::threads());
    std::atomic<std::size_t> next{0};
    par::run_on_workers([&](unsigned worker) {
        auto local = make_local();
        Acc acc{};
        claim_chunks(next, n, 1, [&](std::size_t i) { acc += body(local, i); });
        partial[worker].value = acc;
    });
    Acc total{};
    for (Slot const& slot : partial) total += slot.value;
    return total;
}

struct NoScratch {};

// parallel_reduce without per-worker scratch.
template <class Body>
std::uint64_t parallel_sum(std::size_t n, Body body) {
    return parallel_reduce<std::uint64_t>(n, [] { return NoScratch{}; },
                                          [&](NoScratch, std::size_t i) { return body(i); });
}

// parallel_reduce with a per-worker zeroed hash array of n entries.
template <class Body>
std::uint64_t parallel_sum_hashed(Graph const& g, Body body) {
    return parallel_reduce<std::uint64_t>(g.n, [&] { return std::vector<char>(g.n, 0); }, body);
}

// shared helpers
inline std::uint64_t intersect_mergepath(std::span<const std::uint32_t> a, std::span<const std::uint32_t> b) noexcept {
    std::uint64_t t = 0;
    std::size_t x = 0, y = 0;
    while (x < a.size() && y < b.size()) {
        if (a[x] == b[y]) { ++t; ++x; ++y; }
        else if (a[x] < b[y]) ++x;
        else ++y;
    }
    return t;
}

// Probe the longer list with the shorter one (Sec. 6.3.5, C intersectSizeBinarySearch).
inline std::uint64_t intersect_binary_search(std::span<const std::uint32_t> a, std::span<const std::uint32_t> b) noexcept {
    if (a.size() > b.size()) std::swap(a, b);
    std::uint64_t t = 0;
    for (std::uint32_t l : a) {
        std::size_t bottom = 0, top = b.size();
        while (bottom < top) {
            std::size_t mid = bottom + (top - bottom) / 2;
            if (b[mid] == l) { ++t; break; }
            if (b[mid] < l) bottom = mid + 1;
            else top = mid;
        }
    }
    return t;
}

// Hash the shorter list (Sec. 6.3.5, C intersectSizeHash); serial and parallel EH share it.
inline std::uint64_t intersect_hash(Graph const& g, std::vector<char>& hash, std::uint32_t v,
                                    std::uint32_t w) noexcept {
    auto a = g.neighbors(v);
    auto b = g.neighbors(w);
    if (a.size() >= b.size()) std::swap(a, b);

    std::uint64_t count = 0;
    for (std::uint32_t x : a) hash[x] = 1;
    for (std::uint32_t x : b)
        if (hash[x]) ++count;
    for (std::uint32_t x : a) hash[x] = 0;
    return count;
}

// BFS levels for every connected component.
std::vector<std::uint32_t> bfs_levels(Graph const& g) {
    std::vector<std::uint32_t> level(g.n, kNoLevel);
    std::vector<std::uint32_t> q;
    q.reserve(g.n);
    for (std::uint32_t s = 0; s < g.n; ++s) {
        if (level[s] != kNoLevel) continue;
        level[s] = 0;
        q.clear();
        q.push_back(s);
        for (std::size_t h = 0; h < q.size(); ++h) {
            std::uint32_t v = q[h];
            for (std::uint32_t w : g.neighbors(v))
                if (level[w] == kNoLevel) {
                    level[w] = level[v] + 1;
                    q.push_back(w);
                }
        }
    }
    return level;
}

// Level-synchronous BFS: CAS claims vertices; fetch_add reserves frontier slices.
// Small frontiers run serially to avoid scheduling overhead.
inline constexpr std::size_t kParallelFrontier = 256;

inline std::vector<std::uint32_t> bfs_levels_parallel(Graph const& g) {
    std::vector<std::uint32_t> level(g.n, kNoLevel);
    std::vector<std::uint32_t> cur(g.n), nxt(g.n);

    for (std::uint32_t s = 0; s < g.n; ++s) {
        if (level[s] != kNoLevel) continue;
        level[s] = 0;
        cur[0] = s;
        std::size_t cur_size = 1;

        for (std::uint32_t d = 0; cur_size > 0; ++d) {
            alignas(std::atomic_ref<std::uint64_t>::required_alignment)
                std::uint64_t nxt_size = 0;

            if (cur_size < kParallelFrontier) {
                for (std::size_t i = 0; i < cur_size; ++i)
                    for (std::uint32_t w : g.neighbors(cur[i]))
                        if (level[w] == kNoLevel) {
                            level[w] = d + 1;
                            nxt[nxt_size++] = w;
                        }
            } else {
                std::atomic<std::size_t> next{0};
                par::run_on_workers([&](unsigned) {
                    std::vector<std::uint32_t> local;
                    claim_chunks(next, cur_size, 64, [&](std::size_t i) {
                        for (std::uint32_t w : g.neighbors(cur[i])) {
                            std::uint32_t expect = kNoLevel;
                            if (std::atomic_ref<std::uint32_t>(level[w])
                                    .compare_exchange_strong(expect, d + 1,
                                                             std::memory_order_relaxed))
                                local.push_back(w);
                        }
                    });
                    if (!local.empty()) {
                        const std::uint64_t at =
                            std::atomic_ref<std::uint64_t>(nxt_size)
                                .fetch_add(local.size(), std::memory_order_relaxed);
                        std::ranges::copy(local, nxt.begin() + static_cast<std::ptrdiff_t>(at));
                    }
                });
            }
            cur.swap(nxt);
            cur_size = static_cast<std::size_t>(nxt_size);
        }
    }
    return level;
}

// Covering ratio: horizontal undirected edges / m (Definition 1).
double covering_ratio(Graph const& g, std::span<const std::uint32_t> level) {
    std::uint64_t horiz = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v && level[u] == level[v]) ++horiz;
    return g.num_edges() ? double(horiz) / double(g.num_edges()) : 0.0;
}

// Algorithm 1: Triples
std::uint64_t triples(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v = 0; v < g.n; ++v)
            for (std::uint32_t w = 0; w < g.n; ++w)
                if (g.has_edge(u, v) && g.has_edge(v, w) && g.has_edge(u, w)) ++T;
    return T / 6;
}

// Algorithm 2: Tree-listing (Itai-Rodeh)
std::uint64_t tree_listing(Graph const& g) {
    std::vector<std::vector<std::uint32_t>> adj(g.n);
    for (std::uint32_t v = 0; v < g.n; ++v) {
        auto nb = g.neighbors(v);
        adj[v].assign(nb.begin(), nb.end());
    }
    auto edge_exists = [&](std::uint32_t a, std::uint32_t b) { return std::ranges::binary_search(adj[a], b); };

    std::uint64_t T = 0;
    std::uint64_t remaining = g.num_edges();
    std::vector<std::uint32_t> parent(g.n), q;
    std::vector<char> visited(g.n);

    while (remaining > 0) {
        // Build a BFS forest of the remaining edges.
        std::ranges::fill(parent, kNoLevel);
        std::ranges::fill(visited, char{0});
        for (std::uint32_t s = 0; s < g.n; ++s) {
            if (visited[s]) continue;
            visited[s] = 1;
            q.clear();
            q.push_back(s);
            for (std::size_t h = 0; h < q.size(); ++h) {
                std::uint32_t v = q[h];
                for (std::uint32_t w : adj[v])
                    if (!visited[w]) {
                        visited[w] = 1;
                        parent[w] = v;
                        q.push_back(w);
                    }
            }
        }

        // Count through non-tree edges.
        for (std::uint32_t u = 0; u < g.n; ++u)
            for (std::uint32_t v : adj[u]) {
                if (parent[u] == v || parent[v] == u) continue;  // tree edge
                // A BFS tree cannot close both parent triangles for one non-tree edge.
                if (parent[u] != kNoLevel && edge_exists(parent[u], v)) ++T;
                else if (parent[v] != kNoLevel && edge_exists(parent[v], u)) ++T;
            }

        // Remove the forest edges.
        std::uint64_t removed = 0;
        for (std::uint32_t v = 0; v < g.n; ++v)
            if (parent[v] != kNoLevel) {
                std::uint32_t p = parent[v];
                std::erase(adj[v], p);
                std::erase(adj[p], v);
                ++removed;
            }
        if (removed == 0) break;  // no spanning-forest edge left to peel
        remaining -= removed;
    }
    return T / 2;
}

// Algorithm 3: Vertex-Iterator
std::uint64_t vertex_iterator(Graph const& g) {
    // With both directions stored in CSR, Algorithm 3 has the same loop nest as Algorithm 4.
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u)) T += intersect_mergepath(g.neighbors(u), g.neighbors(v));
    return T / 6;
}

// Algorithm 4: Edge-Iterator
std::uint64_t edge_iterator(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u)) T += intersect_mergepath(g.neighbors(u), g.neighbors(v));
    return T / 6;
}

// Algorithm 5: Forward (F)
std::uint64_t forward(Graph const& g) {
    std::uint64_t T = 0;
    std::vector<std::vector<std::uint32_t>> A(g.n);
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v) {
                T += intersect_mergepath(A[u], A[v]);
                A[v].push_back(u);  // u increases, preserving order.
            }
    return T;
}

// Algorithm 6: Forward-Hashed (FH)
std::uint64_t forward_hashed(Graph const& g) {
    std::uint64_t T = 0;
    std::vector<std::vector<std::uint32_t>> A(g.n);
    std::vector<char> hash(g.n, 0);
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v) {
                for (std::uint32_t w : A[u]) hash[w] = 1;
                for (std::uint32_t w : A[v])
                    if (hash[w]) ++T;
                for (std::uint32_t w : A[u]) hash[w] = 0;
                A[v].push_back(u);
            }
    return T;
}

// Algorithm 7: Parallel Edge Iterator with MergePath (EMP)
std::uint64_t edge_iterator_mergepath_par(Graph const& g) {
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            t += intersect_mergepath(g.neighbors(static_cast<std::uint32_t>(ui)), g.neighbors(v));
        return t;
    });
    return T / 6;
}

// Algorithm 8: Parallel Edge Iterator with Binary Search (EBP)
std::uint64_t edge_iterator_binarysearch_par(Graph const& g) {
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            t += intersect_binary_search(g.neighbors(static_cast<std::uint32_t>(ui)),
                                         g.neighbors(v));
        return t;
    });
    return T / 6;
}

// Algorithm 9: Parallel Edge Iterator with Hash (EHP)
std::uint64_t edge_iterator_hash_par(Graph const& g) {
    const std::uint64_t T = parallel_sum_hashed(g, [&](std::vector<char>& hash, std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            t += intersect_hash(g, hash, static_cast<std::uint32_t>(ui), v);
        return t;
    });
    return T / 6;
}

// Algorithm 10: CETC-Seq
inline std::uint64_t cetc_seq_core(Graph const& g, std::span<const std::uint32_t> level) {
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u) {
        const std::uint32_t lu = level[u];
        for (std::uint32_t v : g.neighbors(u)) {
            if (!(level[v] == lu && u < v)) continue;
            auto a = g.neighbors(u);
            auto b = g.neighbors(v);
            std::size_t x = 0, y = 0;
            while (x < a.size() && y < b.size()) {
                if (a[x] == b[y]) {
                    const std::uint32_t w = a[x];
                    if (lu != level[w] || (lu == level[w] && v < w)) ++T;
                    ++x;
                    ++y;
                } else if (a[x] < b[y]) ++x;
                else ++y;
            }
        }
    }
    return T;
}

std::uint64_t cetc_seq(Graph const& g) { return cetc_seq_core(g, bfs_levels(g)); }

// Algorithm 11: CETC Forward Exchanging (CETC-Seq-FE)
// Follows C tc_bader_hybrid, not the pseudocode: small graphs (CSR entries) or c > 0.7
// use Forward-Hashed rather than Forward.
// kThreshold = 0.7 and kAuthorAdjacencyCutoff = 100'000 (C _BADER_RECURSIVE_BASE) are
// exported from the module interface.

std::uint64_t cetc_seq_fe(Graph const& g) {
    auto level = bfs_levels(g);
    const double c = covering_ratio(g, level);
    if (g.col.size() < kAuthorAdjacencyCutoff || c > kThreshold) return forward_hashed(g);
    return cetc_seq_core(g, level);
}

// Algorithms 12/13: split the edge set by BFS level
// Split horizontal edges into G0 and others into G1, preserving sorted rows.
// Direct CSR construction keeps partitioning linear.
inline std::pair<Graph, Graph> split_by_level(Graph const& g,
                                              std::span<const std::uint32_t> level) {
    Graph g0, g1;
    g0.n = g1.n = g.n;
    g0.row.assign(static_cast<std::size_t>(g.n) + 1, 0);
    g1.row.assign(static_cast<std::size_t>(g.n) + 1, 0);

    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u)) ++(level[u] == level[v] ? g0 : g1).row[u + 1];

    for (std::uint64_t i = 1; i <= g.n; ++i) {
        g0.row[i] += g0.row[i - 1];
        g1.row[i] += g1.row[i - 1];
    }
    g0.col.resize(g0.row[g.n]);
    g1.col.resize(g1.row[g.n]);

    std::vector<std::uint64_t> pos0(g0.row.begin(), g0.row.end() - 1);
    std::vector<std::uint64_t> pos1(g1.row.begin(), g1.row.end() - 1);
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u)) {
            if (level[u] == level[v]) g0.col[pos0[u]++] = v;
            else g1.col[pos1[u]++] = v;
        }
    return {std::move(g0), std::move(g1)};
}

// Match the public C recursive variant by removing vertices isolated in G0.
inline Graph compact_nonisolated(Graph const& g) {
    std::vector<std::uint32_t> renamed(g.n, kNoLevel);
    std::uint32_t n = 0;
    for (std::uint32_t v = 0; v < g.n; ++v)
        if (!g.neighbors(v).empty()) renamed[v] = n++;

    Graph out;
    out.n = n;
    out.row.assign(static_cast<std::size_t>(n) + 1, 0);
    for (std::uint32_t v = 0; v < g.n; ++v)
        if (renamed[v] != kNoLevel)
            out.row[renamed[v] + 1] = out.row[renamed[v]] + g.neighbors(v).size();

    out.col.resize(g.col.size());
    for (std::uint32_t v = 0; v < g.n; ++v)
        if (renamed[v] != kNoLevel) {
            std::size_t at = static_cast<std::size_t>(out.row[renamed[v]]);
            for (std::uint32_t w : g.neighbors(v)) out.col[at++] = renamed[w];
        }
    return out;
}

// Count one-horizontal-edge triangles by driving G1 intersections with G0 edges.
// Algorithms 12-13.
inline std::uint64_t count_cross(Graph const& g0, Graph const& g1) {
    std::uint64_t T = 0;
    std::vector<char> hash(g1.n, 0);
    for (std::uint32_t u = 0; u < g1.n; ++u) {
        for (std::uint32_t v : g1.neighbors(u)) hash[v] = 1;
        for (std::uint32_t v : g0.neighbors(u))
            if (u < v)
                for (std::uint32_t w : g1.neighbors(v))
                    if (hash[w]) ++T;
        for (std::uint32_t v : g1.neighbors(u)) hash[v] = 0;
    }
    return T;
}

// Algorithm 12: CETC Split (CETC-Seq-S)
std::uint64_t cetc_seq_s(Graph const& g) {
    auto level = bfs_levels(g);
    auto [g0, g1] = split_by_level(g, level);
    return forward_hashed(g0) + count_cross(g0, g1);
}

// Algorithm 13: CETC-Split Recursive (CETC-Seq-SR)
// Follows C tc_bader_recursive: recurse while G0 has >= 100,000 CSR entries. BFS tree edges
// always leave G0, so G0 strictly shrinks and recursion terminates.
std::uint64_t cetc_seq_sr(Graph const& g) {
    auto level = bfs_levels(g);
    auto [g0, g1] = split_by_level(g, level);

    std::uint64_t T = 0;
    if (g0.col.size() >= kAuthorAdjacencyCutoff)
        T = cetc_seq_sr(compact_nonisolated(g0));
    else
        T = forward_hashed(g0);

    return T + count_cross(g0, g1);
}

// Algorithm 14: Shared-Memory Parallel CETC (CETC-SM)
std::uint64_t cetc_sm(Graph const& g) {
    auto level = bfs_levels_parallel(g);
    struct Counts {
        std::uint64_t c1 = 0, c2 = 0;
        Counts& operator+=(Counts const& o) { c1 += o.c1; c2 += o.c2; return *this; }
    };
    const Counts c = parallel_reduce<Counts>(
        g.n, [&] { return std::vector<char>(g.n, 0); },
        [&](std::vector<char>& hash, std::size_t ui) {
            Counts t;
            const std::uint32_t u = static_cast<std::uint32_t>(ui);
            const std::uint32_t lu = level[u];
            for (std::uint32_t w : g.neighbors(u)) hash[w] = 1;
            for (std::uint32_t v : g.neighbors(u))
                if (u < v && level[v] == lu)
                    for (std::uint32_t w : g.neighbors(v))
                        if (hash[w]) {
                            if (level[w] != lu) ++t.c1;
                            else ++t.c2;
                        }
            for (std::uint32_t w : g.neighbors(u)) hash[w] = 0;
            return t;
        });
    return c.c1 + c.c2 / 3;
}

// Section 5 variants follow https://github.com/Bader-Research/triangle-counting.
// D = direction-oriented; P = parallel.

// extra intersection primitives
// Clamped lower bound on an inclusive range.
inline std::size_t lower_bound_partition(std::span<const std::uint32_t> list, std::ptrdiff_t s,
                                         std::ptrdiff_t e, std::uint32_t target) noexcept {
    while (s < e) {
        const std::ptrdiff_t mid = s + (e - s) / 2;
        if (list[static_cast<std::size_t>(mid)] == target) return static_cast<std::size_t>(mid);
        if (list[static_cast<std::size_t>(mid)] < target) s = mid + 1;
        else e = mid;
    }
    return static_cast<std::size_t>(s);
}

// Partition intersection around a midpoint and recurse.
inline std::uint64_t intersect_partition(std::span<const std::uint32_t> list, std::ptrdiff_t s1,
                                         std::ptrdiff_t e1, std::ptrdiff_t s2,
                                         std::ptrdiff_t e2) noexcept {
    if (s1 > e1 || s2 > e2) return 0;

    const std::ptrdiff_t mid1 = s1 + (e1 - s1) / 2;
    const std::ptrdiff_t loc2 =
        static_cast<std::ptrdiff_t>(lower_bound_partition(list, s2, e2, list[static_cast<std::size_t>(mid1)]));

    std::ptrdiff_t e21 = loc2;
    std::ptrdiff_t s22 = loc2;
    std::uint64_t count = 0;
    if (list[static_cast<std::size_t>(mid1)] == list[static_cast<std::size_t>(loc2)]) {
        ++count;
        --e21;
        ++s22;
    }
    count += intersect_partition(list, s1, mid1 - 1, s2, e21);
    count += intersect_partition(list, mid1 + 1, e1, s22, e2);
    return count;
}

// Relabel by descending degree, then original id; re-sort adjacency rows.
inline Graph reorder_by_degree(Graph const& g) {
    std::vector<std::uint32_t> perm(g.n);
    std::iota(perm.begin(), perm.end(), 0u);
    std::ranges::sort(perm, [&](std::uint32_t a, std::uint32_t b) {
        const std::uint64_t da = g.row[a + 1] - g.row[a];
        const std::uint64_t db = g.row[b + 1] - g.row[b];
        return da != db ? da > db : a < b;
    });

    std::vector<std::uint32_t> rank(g.n);
    for (std::uint32_t i = 0; i < g.n; ++i) rank[perm[i]] = i;

    Graph out;
    out.n = g.n;
    out.row.assign(static_cast<std::size_t>(g.n) + 1, 0);
    for (std::uint32_t i = 0; i < g.n; ++i)
        out.row[i + 1] = out.row[i] + (g.row[perm[i] + 1] - g.row[perm[i]]);
    out.col.resize(g.col.size());
    for (std::uint32_t i = 0; i < g.n; ++i) {
        std::uint64_t at = out.row[i];
        for (std::uint32_t w : g.neighbors(perm[i])) out.col[static_cast<std::size_t>(at++)] = rank[w];
        std::ranges::sort(std::span{out.col.data() + out.row[i], out.col.data() + out.row[i + 1]});
    }
    return out;
}

// W / WD: wedge checking
std::uint64_t wedge(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t i = 0; i < g.n; ++i) {
        auto nb = g.neighbors(i);
        for (std::uint32_t a : nb)
            for (std::uint32_t b : nb)
                if (a != b)
                    for (std::uint32_t x : g.neighbors(a))
                        if (x == b) { ++T; break; }
    }
    return T / 6;
}

std::uint64_t wedge_do(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t i = 0; i < g.n; ++i) {
        auto nb = g.neighbors(i);
        for (std::uint32_t a : nb) {
            if (a <= i) continue;
            for (std::uint32_t b : nb)
                if (b > a)
                    for (std::uint32_t x : g.neighbors(a))
                        if (x == b) { ++T; break; }
        }
    }
    return T;  // each triangle is found once
}

// edge iterators: the remaining sequential intersection methods
std::uint64_t edge_iterator_do(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v) T += intersect_mergepath(g.neighbors(u), g.neighbors(v));
    return T / 3;
}

std::uint64_t edge_iterator_binarysearch(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u)) T += intersect_binary_search(g.neighbors(u), g.neighbors(v));
    return T / 6;
}

std::uint64_t edge_iterator_binarysearch_do(Graph const& g) {
    std::uint64_t T = 0;
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v) T += intersect_binary_search(g.neighbors(u), g.neighbors(v));
    return T / 3;
}

std::uint64_t edge_iterator_partition(Graph const& g) {
    std::uint64_t T = 0;
    std::span<const std::uint32_t> all{g.col};
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            T += intersect_partition(all, std::ptrdiff_t(g.row[u]), std::ptrdiff_t(g.row[u + 1]) - 1,
                                     std::ptrdiff_t(g.row[v]), std::ptrdiff_t(g.row[v + 1]) - 1);
    return T / 6;
}

std::uint64_t edge_iterator_partition_do(Graph const& g) {
    std::uint64_t T = 0;
    std::span<const std::uint32_t> all{g.col};
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v)
                T += intersect_partition(all, std::ptrdiff_t(g.row[u]),
                                         std::ptrdiff_t(g.row[u + 1]) - 1, std::ptrdiff_t(g.row[v]),
                                         std::ptrdiff_t(g.row[v + 1]) - 1);
    return T / 3;
}

std::uint64_t edge_iterator_hash(Graph const& g) {
    std::uint64_t T = 0;
    std::vector<char> hash(g.n, 0);
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u)) T += intersect_hash(g, hash, u, v);
    return T / 6;
}

std::uint64_t edge_iterator_hash_do(Graph const& g) {
    std::uint64_t T = 0;
    std::vector<char> hash(g.n, 0);
    for (std::uint32_t u = 0; u < g.n; ++u)
        for (std::uint32_t v : g.neighbors(u))
            if (u < v) T += intersect_hash(g, hash, u, v);
    return T / 3;
}

// FHD, CETC-Seq-D, CETC-Seq-SD: degree ordering
std::uint64_t forward_hashed_degree(Graph const& g) { return forward_hashed(reorder_by_degree(g)); }

std::uint64_t cetc_seq_d(Graph const& g) {
    const Graph h = reorder_by_degree(g);
    return cetc_seq_core(h, bfs_levels(h));
}

std::uint64_t cetc_seq_sd(Graph const& g) { return cetc_seq_s(reorder_by_degree(g)); }

// TS: tri_simple (Davis)
// Masked A*A accumulation; each triangle contributes six matches.
std::uint64_t davis(Graph const& g) {
    std::vector<char> mark(g.n, 0);
    std::uint64_t T = 0;
    for (std::uint32_t j = 0; j < g.n; ++j) {
        for (std::uint32_t i : g.neighbors(j)) mark[i] = 1;
        for (std::uint32_t k : g.neighbors(j))
            for (std::uint32_t i : g.neighbors(k)) T += static_cast<std::uint64_t>(mark[i]);
        for (std::uint32_t i : g.neighbors(j)) mark[i] = 0;
    }
    return T / 6;
}

// LA: linear algebra without matrix multiplication (Low et al.)
// Check bounds before row access; the C reference uses pointer arithmetic.
std::uint64_t low(Graph const& g) {
    const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(g.n);
    if (n < 3) return 0;

    std::uint64_t delta = 0;
    for (std::ptrdiff_t i = 1; i < n - 1; ++i) {
        const std::ptrdiff_t bound = static_cast<std::ptrdiff_t>(g.row[i + 1]);
        const std::ptrdiff_t x_begin = static_cast<std::ptrdiff_t>(g.row[i]);
        const std::uint32_t col_x_max = static_cast<std::uint32_t>(i - 1);

        std::ptrdiff_t x_end = x_begin;
        while (x_end < bound && g.col[static_cast<std::size_t>(x_end)] < col_x_max) ++x_end;
        if (x_end == bound || g.col[static_cast<std::size_t>(x_end)] > col_x_max) --x_end;

        const std::ptrdiff_t y_begin = x_end + 1;
        const std::ptrdiff_t num_y = bound - 1 - y_begin + 1;
        const std::ptrdiff_t num_x = x_end - x_begin + 1;
        const std::uint32_t y_first = static_cast<std::uint32_t>(i + 1);

        for (std::ptrdiff_t j = 0; j < num_y; ++j) {
            const std::uint32_t y = g.col[static_cast<std::size_t>(y_begin + j)];
            if (y < y_first) continue;
            std::ptrdiff_t a = static_cast<std::ptrdiff_t>(g.row[y]);
            const std::ptrdiff_t a_max = static_cast<std::ptrdiff_t>(g.row[y + 1]);
            std::ptrdiff_t x = x_begin;
            for (std::ptrdiff_t k = 0; k < num_x; ++k) {
                if (a >= a_max || g.col[static_cast<std::size_t>(a)] > col_x_max) break;
                const std::uint32_t target = g.col[static_cast<std::size_t>(x)];
                while (a < a_max && g.col[static_cast<std::size_t>(a)] < target) ++a;
                if (a < a_max && g.col[static_cast<std::size_t>(a)] == target) ++delta;
                ++x;
            }
        }
    }
    return delta;
}

// parallel variants
std::uint64_t wedge_par(Graph const& g) {
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ii) {
        std::uint64_t t = 0;
        auto nb = g.neighbors(std::uint32_t(ii));
        for (std::uint32_t a : nb)
            for (std::uint32_t b : nb)
                if (a != b)
                    for (std::uint32_t x : g.neighbors(a))
                        if (x == b) { ++t; break; }
        return t;
    });
    return T / 6;
}

std::uint64_t wedge_do_par(Graph const& g) {
    return parallel_sum(g.n, [&](std::size_t ii) {
        std::uint64_t t = 0;
        const std::uint32_t i = std::uint32_t(ii);
        auto nb = g.neighbors(i);
        for (std::uint32_t a : nb) {
            if (a <= i) continue;
            for (std::uint32_t b : nb)
                if (b > a)
                    for (std::uint32_t x : g.neighbors(a))
                        if (x == b) { ++t; break; }
        }
        return t;
    });
}

std::uint64_t edge_iterator_mergepath_do_par(Graph const& g) {
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            if (ui < v)
                t += intersect_mergepath(g.neighbors(static_cast<std::uint32_t>(ui)),
                                         g.neighbors(v));
        return t;
    });
    return T / 3;
}

std::uint64_t edge_iterator_binarysearch_do_par(Graph const& g) {
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            if (ui < v)
                t += intersect_binary_search(g.neighbors(static_cast<std::uint32_t>(ui)),
                                             g.neighbors(v));
        return t;
    });
    return T / 3;
}

std::uint64_t edge_iterator_partition_par(Graph const& g) {
    std::span<const std::uint32_t> all{g.col};
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            t += intersect_partition(all, std::ptrdiff_t(g.row[ui]),
                                     std::ptrdiff_t(g.row[ui + 1]) - 1,
                                     std::ptrdiff_t(g.row[v]), std::ptrdiff_t(g.row[v + 1]) - 1);
        return t;
    });
    return T / 6;
}

std::uint64_t edge_iterator_partition_do_par(Graph const& g) {
    std::span<const std::uint32_t> all{g.col};
    const std::uint64_t T = parallel_sum(g.n, [&](std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            if (ui < v)
                t += intersect_partition(all, std::ptrdiff_t(g.row[ui]),
                                         std::ptrdiff_t(g.row[ui + 1]) - 1,
                                         std::ptrdiff_t(g.row[v]),
                                         std::ptrdiff_t(g.row[v + 1]) - 1);
        return t;
    });
    return T / 3;
}

std::uint64_t edge_iterator_hash_do_par(Graph const& g) {
    const std::uint64_t T = parallel_sum_hashed(g, [&](std::vector<char>& hash, std::size_t ui) {
        std::uint64_t t = 0;
        for (std::uint32_t v : g.neighbors(static_cast<std::uint32_t>(ui)))
            if (ui < v)
                t += intersect_hash(g, hash, static_cast<std::uint32_t>(ui), v);
        return t;
    });
    return T / 3;
}

}  // namespace cetc
