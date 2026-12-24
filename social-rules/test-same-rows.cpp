#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <source_location>
#include <tuple>
#include <type_traits>
#include <utility>
#include "reserve-rows.hpp"
#include "growable-array.hpp"
namespace array_form {
#include "operator-tree.hpp"
#define RULES rule_list rules{
#include "random-rules.inl"
#undef RULES
void rule_error(const char* message) { std::puts(message); __builtin_trap(); }
} // namespace array_form
namespace typed_form {
#include "typed-expressions.hpp"
#define RULES auto rules = std::tuple{
constexpr auto without_new_values(auto f) { return f; }
#include "random-rules.inl"
#undef RULES
void rule_error(const char* message) { std::puts(message); __builtin_trap(); }
} // namespace typed_form
using usize = std::size_t;
template<typename A, typename B> bool has_same_rows(const A& x, const B& y)
{
    if (x.count != y.count || x.latest_count != y.latest_count)
        return false;
    auto as_numbers = [](auto& r) { const auto& [...f] = r; return std::array{std::uint64_t(f)...}; };
    for (usize j = 0; j < x.count; j++)
        if (as_numbers(x.rows[j]) != as_numbers(y.rows[j]))
            return false;
    return true;
}
static array_form::social interpreted, compiled;
static typed_form::social typed;
int main()
{
    std::uint64_t state = 1;
    auto random = [&](std::uint64_t below) { state = state * 6364136223846793005u + 1442695040888963407u; return (state >> 33) % below; };
    usize total = 0;
    for (int round = 0; round < 200; round++)
    {
        auto each_world = [&](auto f) { f(interpreted); f(compiled); f(typed); };
        each_world([](auto& w) { w.claims.count = w.claims.latest_count = w.acquainted.count = w.acquainted.latest_count = w.identified.count = w.identified.latest_count = 0; });
        for (int run = 0; run < 5; run++)
        {
            for (usize j = random(6); j > 0; j--)
            {
                auto who = random(12) + 1, event = random(4), suspect = random(2) ? random(12) + 1 : 100 + random(4), teller = random(12) + 1, from = random(2);
                each_world([&](auto& w) { using row = std::remove_reference_t<decltype(w.claims)>::row; w.claims.add(row{who, std::uint32_t(event), suspect, decltype(row{}.from)(from), teller}); });
            }
            for (usize j = random(5); j > 0; j--)
            {
                auto who = random(12) + 1, other = random(12) + 1;
                each_world([&](auto& w) { w.acquainted.add({who, other}); });
            }
            for (usize j = random(3); j > 0; j--)
            {
                auto who = random(12) + 1, unknown = 100 + random(4), person = random(2) ? random(12) + 1 : 100 + random(4), teller = random(12) + 1;
                each_world([&](auto& w) { using row = std::remove_reference_t<decltype(w.identified)>::row; w.identified.add(row{who, unknown, person, decltype(row{}.from)(1), teller}); });
            }
            each_world([](auto& w) { w.claims.commit(); w.acquainted.commit(); w.identified.commit(); });
            for (auto& r : array_form::rules)
                array_form::run(&interpreted, r);
            [&]<usize... I>(std::index_sequence<I...>) { (array_form::run_compiled<array_form::rules, I>(&compiled), ...); }(std::make_index_sequence<std::size(array_form::rules)>{});
            typed_form::run_rules<typed_form::rules>(typed);
            each_world([](auto& w) { w.claims.commit(); w.acquainted.commit(); w.identified.commit(); });
            if (!has_same_rows(interpreted.claims, compiled.claims) || !has_same_rows(interpreted.claims, typed.claims))
            {
                std::printf("round %d run %d differs: %zu %zu %zu\n", round, run, interpreted.claims.count, compiled.claims.count, typed.claims.count);
                return 1;
            }
        }
        total += interpreted.claims.count;
    }
    std::printf("same rows, %zu claims over 200 rounds\n", total);
}
