#include "compat/array-size.hpp"
#include "compat/assert.hpp"
#include "compat/sorted-string-map.inl"
#include "random/random.hpp"
#include <cstring>
#include <utility>
#include <cr/Array.h>
#include <cr/StringView.h>
#include <benchmark/benchmark.h>

namespace floormat {

template class sorted_string_map<u32>;

namespace {

constexpr u32 num_key_digits = 3, key_digit_base = 36;
constexpr u32 num_distinct_keys = key_digit_base * key_digit_base * key_digit_base;

// Whether each of the 8 lookups in the timed loop's body succeeds.
constexpr bool is_key_present[] = { false, false, true, false, false, true, false, false, };

void write_key(char* out, StringView prefix, u32 value)
{
    if (!prefix.isEmpty())
        std::memcpy(out, prefix.data(), prefix.size());
    out += prefix.size();
    for (u32 i = num_key_digits; i-- > 0; value /= key_digit_base)
        out[i] = "0123456789abcdefghijklmnopqrstuvwxyz"[value % key_digit_base];
}

Array<u32> make_shuffled_indices(Random::xoshiro256starstar& rng, u32 n)
{
    Array<u32> ret{NoInit, n};
    for (u32 i = 0; i < n; i++)
        ret[i] = i;
    for (u32 i = n; i-- > 1; )
        std::swap(ret[i], ret[u32((Random::next(rng) >> 32) * (i + 1) >> 32)]);
    return ret;
}

void SortedStringMap_Contains(benchmark::State& state, StringView prefix)
{
    const auto n = (u32)state.range(0);
    constexpr auto num_unrolled = (u32)array_size(is_key_present);
    fm_assert(n % num_unrolled == 0 && 2*n <= num_distinct_keys);
    const auto key_size = (u32)prefix.size() + num_key_digits;

    // Odd values are in the map. Even ones aren't, and each sorts next to a key that is.
    sorted_string_map<u32> m;
    m.reserve(n);
    Array<char> buf{NoInit, key_size};
    for (u32 i = 0; i < n; i++)
    {
        write_key(buf.data(), prefix, 2*i + 1);
        m.try_emplace(StringView{buf.data(), key_size}, i);
    }
    fm_assert(m.size() == n);

    Random::xoshiro256starstar rng;
    Random::seed(rng, n);
    const auto present = make_shuffled_indices(rng, n), missing = make_shuffled_indices(rng, n);
    Array<char> keys{NoInit, usize{n} * key_size};
    u32 num_present = 0;
    for (u32 i = 0; i < n; i++)
    {
        const bool is_present = is_key_present[i % num_unrolled];
        write_key(keys.data() + usize{i} * key_size, prefix, is_present ? 2*present[i] + 1 : 2*missing[i]);
        num_present += is_present;
    }

    const auto key = [chars = keys.data(), key_size](u32 i) {
        return StringView{chars + usize{i} * key_size, key_size};
    };

    u64 num_found = 0;
    for (auto _ : state)
    {
        // Adding the results up keeps the loop from branching on them.
        static_assert(num_unrolled == 8);
        for (u32 i = 0; i < n; i += num_unrolled)
        {
            num_found += m.contains(key(i + 0));
            num_found += m.contains(key(i + 1));
            num_found += m.contains(key(i + 2));
            num_found += m.contains(key(i + 3));
            num_found += m.contains(key(i + 4));
            num_found += m.contains(key(i + 5));
            num_found += m.contains(key(i + 6));
            num_found += m.contains(key(i + 7));
        }
        benchmark::DoNotOptimize(num_found);
    }
    fm_assert(num_found == u64{num_present} * (u64)state.iterations());
    state.counters["lookup"] = benchmark::Counter(n, benchmark::Counter::kIsIterationInvariantRate | benchmark::Counter::kInvert);
}
BENCHMARK_CAPTURE(SortedStringMap_Contains, short_keys, ""_s)
    ->ArgName("n")->Arg(10000)->Unit(benchmark::kMicrosecond);
BENCHMARK_CAPTURE(SortedStringMap_Contains, prefixed_keys, "images/scenery/furniture/office-"_s)
    ->ArgName("n")->Arg(10000)->Unit(benchmark::kMicrosecond);

} // namespace

} // namespace floormat
