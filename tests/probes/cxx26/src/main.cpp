// Reflection over another module's declarations, expansion statements and contracts.
import std;
import probe.kern;

using Fn = std::uint64_t (*)(int);
struct Row { std::string_view id; std::string_view label; bool parallel; Fn fn; };

// Labels and classification come from annotations on the declarations; IDs stay explicit.
template <std::meta::info F>
consteval Row row(std::string_view id) {
    auto labels = std::meta::annotations_of_with_type(F, ^^probe::label);
    auto label = std::meta::extract<probe::label>(labels[0]);
    bool parallel = !std::meta::annotations_of_with_type(F, ^^probe::parallel_tag).empty();
    return Row{id, label.text, parallel, &[:F:]};
}

consteval std::size_t annotated_functions() {
    std::size_t n = 0;
    for (auto m : std::meta::members_of(^^probe, std::meta::access_context::unchecked()))
        if (std::meta::is_function(m) && !std::meta::annotations_of_with_type(m, ^^probe::label).empty())
            ++n;
    return n;
}

constexpr Row kRows[] = {row<^^probe::alpha>("a"), row<^^probe::beta>("b")};
static_assert(annotated_functions() == 2);
static_assert(kRows[0].label == "Alg 2" && !kRows[0].parallel);
static_assert(kRows[1].label == "-" && kRows[1].parallel);
static_assert(std::meta::identifier_of(^^probe::alpha) == "alpha");

int main(int argc, char** argv) {
    const std::string_view mode = argc > 1 ? argv[1] : "reflection";
    if (mode == "reflection") {
        static constexpr auto members = std::define_static_array(
            std::meta::members_of(^^probe, std::meta::access_context::unchecked()));
        int functions = 0;
        template for (constexpr auto m : members) {
            if constexpr (std::meta::is_function(m)) ++functions;
        }
        for (auto const& r : kRows) std::println("{} {} {} {}", r.id, r.label, r.parallel, r.fn(20));
        std::println("functions in namespace probe: {}", functions);
        return functions == 4 && kRows[0].fn(20) == 40 && kRows[1].fn(20) == 21 ? 0 : 1;
    }
    if (mode == "contract-assert") std::println("returned {}", probe::asserted_sum(1, 0));
    if (mode == "precondition") std::println("returned {}", probe::checked_sum(1, 0));
    return 0;
}
