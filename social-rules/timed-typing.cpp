#define main test_main
#include "test-typed-commands.cpp"
#undef main
#include <algorithm>
#include <chrono>

int main()
{
    using clock = std::chrono::steady_clock;
    constexpr usize num_runs = 41;
    const char* text = "tell bob that the baker was killed by alice";
    for (u64 num_people : {0, 15, 45, 95, 195, 995})
        for (bool is_compiled : {false, true})
        {
            std::array<double, num_runs> start_times, longest_times, total_times;
            usize num_items = 0, num_expected = 0, num_next = 0;
            for (usize k = 0; k < num_runs; k++)
            {
                auto g = make_game(num_people);
                auto t0 = clock::now();
                run_until_no_new_rows(*g, is_compiled);
                double start = std::chrono::duration<double, std::micro>(clock::now() - t0).count(), longest = 0, total = 0;
                for (auto* first = text; *first; )
                {
                    auto* last = find_word_end(first);
                    auto t1 = clock::now();
                    g->words.add({g->num_words++, find_word(first, last)});
                    run_until_no_new_rows(*g, is_compiled);
                    double us = std::chrono::duration<double, std::micro>(clock::now() - t1).count();
                    longest = std::max(longest, us), total += us;
                    first = *last ? last + 1 : last;
                }
                start_times[k] = start, longest_times[k] = longest, total_times[k] = total;
                num_items = g->items.count, num_expected = g->expected_symbols.count, num_next = g->next_words.count;
            }
            auto print = [](const char* name, std::array<double, num_runs>& v) {
                std::sort(v.begin(), v.end());
                std::printf("  %s %8.1f %8.1f %8.1f", name, v.front(), v[v.size() / 2], v.back());
            };
            std::printf("%4d people %s items %5zu expected %5zu next %5zu", int(num_people) + 5, is_compiled ? "compiled   " : "interpreted", num_items, num_expected, num_next);
            print("start", start_times), print("slowest word", longest_times), print("sentence", total_times);
            std::puts("");
        }
}
