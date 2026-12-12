// The canonical algorithm registry shared by the CLI and the deterministic fuzz test.
// Order, IDs, paper labels and the parallel classification are the reproduction's public
// interface: the CLI lists and runs algorithms in this order, and benchmark/run.py parses
// these IDs and labels from its output.
export module cetc.registry;
import std;
import cetc.graph;
import cetc.kernels;

export namespace cetc::registry {

using Kernel = std::uint64_t (*)(Graph const&);

struct Entry {
    std::string_view name;  // CLI ID (-a)
    std::string_view alg;   // paper pseudocode label, or "-" for a Section 5 variant
    bool parallel;
    Kernel fn;
};

// A kernel is a function taking the shared CSR and returning the triangle count; nothing that
// merely converts to that signature qualifies.
template <class F>
concept kernel_function = std::same_as<F, std::uint64_t(Graph const&)>;

// Entries name the kernel by reference, so a registered kernel pointer is never null by
// construction. (A compile-time comparison of the address of a function defined in another
// module is not a constant expression under -fno-delete-null-pointer-checks, which the
// UBSan build implies.)
template <auto& F>
    requires kernel_function<std::remove_reference_t<decltype(F)>>
consteval Entry entry(std::string_view name, std::string_view alg, bool parallel) {
    return {name, alg, parallel, &F};
}

inline constexpr Entry kAlgorithms[] = {
    // entry<kernel>(ID from Sec. 5, paper pseudocode label, parallel)
    entry<cetc::triples>("triples", "Alg 1", false),
    entry<cetc::tree_listing>("ir", "Alg 2", false),
    entry<cetc::vertex_iterator>("vertex", "Alg 3", false),
    entry<cetc::wedge>("w", "-", false),
    entry<cetc::wedge_do>("wd", "-", false),
    entry<cetc::edge_iterator>("em", "Alg 4", false),
    entry<cetc::edge_iterator_do>("emd", "-", false),
    entry<cetc::edge_iterator_binarysearch>("eb", "-", false),
    entry<cetc::edge_iterator_binarysearch_do>("ebd", "-", false),
    entry<cetc::edge_iterator_partition>("et", "-", false),
    entry<cetc::edge_iterator_partition_do>("etd", "-", false),
    entry<cetc::edge_iterator_hash>("eh", "-", false),
    entry<cetc::edge_iterator_hash_do>("ehd", "-", false),
    entry<cetc::forward>("f", "Alg 5", false),
    entry<cetc::forward_hashed>("fh", "Alg 6", false),
    entry<cetc::forward_hashed_degree>("fhd", "-", false),
    entry<cetc::davis>("ts", "-", false),
    entry<cetc::low>("la", "-", false),
    entry<cetc::cetc_seq>("cetc-seq", "Alg 10", false),
    entry<cetc::cetc_seq_d>("cetc-seq-d", "-", false),
    entry<cetc::cetc_seq_fe>("cetc-seq-fe", "Alg 11", false),
    entry<cetc::cetc_seq_s>("cetc-seq-s", "Alg 12", false),
    entry<cetc::cetc_seq_sd>("cetc-seq-sd", "-", false),
    entry<cetc::cetc_seq_sr>("cetc-seq-sr", "Alg 13", false),
    entry<cetc::wedge_par>("wp", "-", true),
    entry<cetc::wedge_do_par>("wdp", "-", true),
    entry<cetc::edge_iterator_mergepath_par>("emp", "Alg 7", true),
    entry<cetc::edge_iterator_mergepath_do_par>("emdp", "-", true),
    entry<cetc::edge_iterator_binarysearch_par>("ebp", "Alg 8", true),
    entry<cetc::edge_iterator_binarysearch_do_par>("ebdp", "-", true),
    entry<cetc::edge_iterator_partition_par>("etp", "-", true),
    entry<cetc::edge_iterator_partition_do_par>("etdp", "-", true),
    entry<cetc::edge_iterator_hash_par>("ehp", "Alg 9", true),
    entry<cetc::edge_iterator_hash_do_par>("ehdp", "-", true),
    entry<cetc::cetc_sm>("cetc-sm", "Alg 14", true),
};

// Alg 1 is O(n^3); the CLI runs it only on request.
inline constexpr std::string_view kOptIn = "triples";

// The entry with this ID; a compile-time lookup of an unknown ID does not compile.
consteval Entry const& find(std::string_view name) {
    for (auto const& e : kAlgorithms)
        if (e.name == name) return e;
    throw "unknown algorithm ID";
}

}  // namespace cetc::registry

namespace cetc::registry {

consteval bool ids_are_distinct_and_nonempty() {
    for (std::size_t i = 0; i < std::size(kAlgorithms); ++i) {
        if (kAlgorithms[i].name.empty() || kAlgorithms[i].alg.empty()) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (kAlgorithms[i].name == kAlgorithms[j].name) return false;
    }
    return true;
}

// Paper algorithms 1-14 appear exactly once each, under the label "Alg <k>".
consteval bool paper_labels_are_complete() {
    for (int k = 1; k <= 14; ++k) {
        int seen = 0;
        for (auto const& e : kAlgorithms) {
            if (!e.alg.starts_with("Alg ")) continue;
            int value = 0;
            for (char ch : e.alg.substr(4)) value = value * 10 + (ch - '0');
            if (value == k) ++seen;
        }
        if (seen != 1) return false;
    }
    std::size_t labelled = 0;
    for (auto const& e : kAlgorithms)
        if (e.alg != "-") ++labelled;
    return labelled == 14;
}

consteval std::size_t count_parallel() {
    std::size_t n = 0;
    for (auto const& e : kAlgorithms) n += e.parallel ? 1 : 0;
    return n;
}

// Sequential entries precede parallel ones, as in the reference table.
consteval bool sequential_before_parallel() {
    bool parallel_seen = false;
    for (auto const& e : kAlgorithms) {
        if (parallel_seen && !e.parallel) return false;
        parallel_seen = parallel_seen || e.parallel;
    }
    return true;
}

static_assert(std::size(kAlgorithms) == 35, "the reproduction has 35 algorithms");
static_assert(count_parallel() == 11, "11 parallel algorithms");
static_assert(std::size(kAlgorithms) - count_parallel() == 24, "24 sequential algorithms");
static_assert(ids_are_distinct_and_nonempty());
static_assert(paper_labels_are_complete());
static_assert(sequential_before_parallel());
static_assert(kAlgorithms[0].name == kOptIn && kAlgorithms[0].alg == "Alg 1");
static_assert(kAlgorithms[std::size(kAlgorithms) - 1].name == "cetc-sm");
static_assert(find("cetc-seq-sr").alg == "Alg 13");

}  // namespace cetc::registry
