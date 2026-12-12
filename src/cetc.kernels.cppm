// Triangle-counting kernels: the 35 algorithm entry points and the helpers that the CLI and
// the deterministic fuzz test use directly. Definitions live in cetc.kernels.cpp, so the
// private helpers (intersections, splitting, compaction, reordering) stay in one translation
// unit with the kernels that call them.
export module cetc.kernels;
import std;
import cetc.graph;

export namespace cetc {

// BFS levels for every connected component, and the covering ratio they induce.
std::vector<std::uint32_t> bfs_levels(Graph const& g);
double covering_ratio(Graph const& g, std::span<const std::uint32_t> level);

// CETC-Seq-FE switches to Forward-Hashed below the cutoff or above the threshold; the
// recursive split stops at the same cutoff (C _BADER_RECURSIVE_BASE).
inline constexpr double kThreshold = 0.7;
inline constexpr std::size_t kAuthorAdjacencyCutoff = 100'000;

// Paper algorithms 1-14.
std::uint64_t triples(Graph const& g);                         // Alg 1
std::uint64_t tree_listing(Graph const& g);                    // Alg 2
std::uint64_t vertex_iterator(Graph const& g);                 // Alg 3
std::uint64_t edge_iterator(Graph const& g);                   // Alg 4
std::uint64_t forward(Graph const& g);                         // Alg 5
std::uint64_t forward_hashed(Graph const& g);                  // Alg 6
std::uint64_t edge_iterator_mergepath_par(Graph const& g);     // Alg 7
std::uint64_t edge_iterator_binarysearch_par(Graph const& g);  // Alg 8
std::uint64_t edge_iterator_hash_par(Graph const& g);          // Alg 9
std::uint64_t cetc_seq(Graph const& g);                        // Alg 10
std::uint64_t cetc_seq_fe(Graph const& g);                     // Alg 11
std::uint64_t cetc_seq_s(Graph const& g);                      // Alg 12
std::uint64_t cetc_seq_sr(Graph const& g);                     // Alg 13
std::uint64_t cetc_sm(Graph const& g);                         // Alg 14

// Section 5 comparison variants.
std::uint64_t wedge(Graph const& g);
std::uint64_t wedge_do(Graph const& g);
std::uint64_t edge_iterator_do(Graph const& g);
std::uint64_t edge_iterator_binarysearch(Graph const& g);
std::uint64_t edge_iterator_binarysearch_do(Graph const& g);
std::uint64_t edge_iterator_partition(Graph const& g);
std::uint64_t edge_iterator_partition_do(Graph const& g);
std::uint64_t edge_iterator_hash(Graph const& g);
std::uint64_t edge_iterator_hash_do(Graph const& g);
std::uint64_t forward_hashed_degree(Graph const& g);
std::uint64_t cetc_seq_d(Graph const& g);
std::uint64_t cetc_seq_sd(Graph const& g);
std::uint64_t davis(Graph const& g);
std::uint64_t low(Graph const& g);
std::uint64_t wedge_par(Graph const& g);
std::uint64_t wedge_do_par(Graph const& g);
std::uint64_t edge_iterator_mergepath_do_par(Graph const& g);
std::uint64_t edge_iterator_binarysearch_do_par(Graph const& g);
std::uint64_t edge_iterator_partition_par(Graph const& g);
std::uint64_t edge_iterator_partition_do_par(Graph const& g);
std::uint64_t edge_iterator_hash_do_par(Graph const& g);

}  // namespace cetc
