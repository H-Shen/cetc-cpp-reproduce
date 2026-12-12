module probe.kern;
import std;

namespace probe {
std::uint64_t alpha(int x) { return static_cast<std::uint64_t>(x) * 2; }
std::uint64_t beta(int x) { return static_cast<std::uint64_t>(x) + 1; }
int checked_sum(const int a, const int b) { return a + b; }
int asserted_sum(const int a, const int b) {
    contract_assert(b != 0);
    return a + b;
}
}  // namespace probe
