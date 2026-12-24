// Runs rules written in Lisp and the same rules written in C++ on random worlds, and compares the rows.
#include "lisp-and-cpp-rules.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

constexpr u32 num_rules = std::size(cpp_rules);
static_assert(num_rules == lisp_rules.size());

struct random_numbers
{
    u64 state;
    u64 number_below(u64 limit)
    {
        state = state * 6364136223846793005u + 1442695040888963407u;
        return (state >> 33) % limit;
    }
    u64 next_person() { return number_below(9) + 1; }
};
static void fill_world(social& w, random_numbers& random)
{
    for (u64 i = random.number_below(12); i--; )
    {
        u64 list_size = random.number_below(3);
        w.claims.add({random.next_person(), u32(random.number_below(3)), random.number_below(10),
                      list_size > 0 ? random.next_person() : 0, list_size > 1 ? random.next_person() : 0});
    }
    for (u64 i = random.number_below(12); i--; )
        w.acquainted.add({random.next_person(), random.next_person()});
    for (u64 i = random.number_below(12); i--; )
        w.enemies.add({random.next_person(), random.next_person()});
    for (u64 i = random.number_below(24); i--; )
        w.feelings.add({random.next_person(), mood(random.number_below(3)), bool(random.number_below(2)),
                        char32_t(U'a' + random.number_below(2)), i8(random.number_below(4) - 2)});
    w.commit();
}
template<typename T> static bool has_same_rows(const T& a, const T& b)
{
    if (a.count != b.count || a.latest_count != b.latest_count)
        return false;
    for (usize i = 0; i < a.count; i++)
        if (as_tuple(a.rows[i]) != as_tuple(b.rows[i]))
            return false;
    return true;
}
static bool is_same_world(const social& a, const social& b)
{
    return has_same_rows(a.claims, b.claims) && has_same_rows(a.acquainted, b.acquainted) && has_same_rows(a.enemies, b.enemies)
        && has_same_rows(a.doubted, b.doubted) && has_same_rows(a.heard_twice, b.heard_twice) && has_same_rows(a.feelings, b.feelings);
}

int main()
{
    constexpr u32 num_worlds = 6000, max_runs_per_world = 3;
    auto heap_rules = lisp::read_rules({lisp_text, sizeof(lisp_text) - 1}, "rules.lisp"_s, {names.data(), names.size()});
    if (heap_rules.has_error() || heap_rules.rules.size() != num_rules)
    {
        std::printf("%.*s\n", int(heap_rules.error.size()), heap_rules.error.data());
        return 1;
    }
    std::array<u32, num_rules> num_worlds_with_new_rows{};
    u32 num_differences = 0;
    for (u32 seed = 0; seed < num_worlds; seed++)
    {
        random_numbers random{seed * 0x9E3779B97F4A7C15u};
        // Half of the worlds run a single rule, because other rules could hide what it does.
        u32 single_rule = seed % num_rules;
        u64 enabled_rules = seed / num_rules % 2 ? u64{1} << single_rule : random.number_below(u64{1} << num_rules);
        std::array<social, 4> worlds;
        for (auto& w : worlds)
        {
            auto same_numbers = random;
            fill_world(w, same_numbers);
        }
        for (u32 i = 0; i < max_runs_per_world && worlds[0].has_new_rows(); i++)
        {
            [&]<usize... R>(std::index_sequence<R...>) {
                ([&] {
                    if (enabled_rules >> R & 1)
                    {
                        run(&worlds[0], cpp_rules[R]);
                        run(&worlds[1], lisp_rules[R]);
                        run_compiled<lisp_rules, R>(&worlds[2]);
                        run(&worlds[3], heap_rules.rules[R]);
                    }
                }(), ...);
            }(std::make_index_sequence<num_rules>{});
            for (auto& w : worlds)
                w.commit();
            if (enabled_rules == u64{1} << single_rule && !i)
                num_worlds_with_new_rows[single_rule] += worlds[0].has_new_rows();
            for (u32 j = 1; j < worlds.size(); j++)
                if (!is_same_world(worlds[0], worlds[j]))
                {
                    if (num_differences++ < 10)
                        std::printf("seed %u, run %u, rules %lx: world %u differs\n", seed, i, (unsigned long)enabled_rules, j);
                }
        }
    }
    std::printf("%u differences\nworlds where a single rule added rows:", num_differences);
    bool has_idle_rule = false;
    for (u32 count : num_worlds_with_new_rows)
    {
        std::printf(" %u", count);
        has_idle_rule |= !count;
    }
    std::puts("");
    return num_differences || has_idle_rule;
}
