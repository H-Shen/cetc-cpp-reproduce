// Declarations whose metadata the probe reads through reflection, and contracts on a module
// interface.
export module probe.kern;
import std;

export namespace probe {

struct label { char const* text; };  // annotation payload; the text must have static storage
struct parallel_tag {};

[[=label{std::define_static_string("Alg 2")}]] std::uint64_t alpha(int x);
[[=label{std::define_static_string("-")}, =parallel_tag{}]] std::uint64_t beta(int x);

// A precondition on a declaration in the module interface, defined in the implementation unit.
int checked_sum(const int a, const int b) pre(b != 0);

// A contract_assert inside a function defined in the implementation unit.
int asserted_sum(const int a, const int b);

}  // namespace probe
