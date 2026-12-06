#include "hash-table-load-factor.hpp"
#include "assert.hpp"
#include "array-size.hpp"
#include "lower-bound.hpp"
#include <cr/Math.h>
#include <mg/Functions.h>

namespace floormat::Hash {

namespace {

struct Entry
{
    float load_factor;
    u32 max_capacity;
};

constexpr Entry open_addressing_load_factor_table[] = {
    { 0.80f,          32},
    { 0.75f,         250},
    { 0.70f,       2'500},
    { 0.60f,      25'000},
    { 0.55f,     250'000},
    { 0.50f,   2'500'000},
    { 0.45f,  10'000'000},
    { 0.40f, 100'000'000},
};

constexpr Entry separate_chaining_load_factor_table[] = {
    { 1.500f,          32 }, // 2^5 (Fits in L1 cache)
    { 1.250f,         256 }, // 2^8 (Fits in L1 cache)
    { 1.000f,       4'096 }, // 2^12 (Spilling to L2 cache)
    { 0.875f,      65'536 }, // 2^16 (Spilling to L3 cache)
    { 0.750f,   1'048'576 }, // 2^20 (Spilling to Main RAM)
    { 0.650f, 268'435'456 }, // 2^28 (Spilling to Main RAM)
};

constexpr float get_value(usize element_count, const auto& table)
{
    const auto* it = lower_bound(table, element_count, [](const Entry& a, usize b) { return a.max_capacity < b; });
    auto i = Utility::min((usize)(it - table), array_size(table)-1);
    return table[i].load_factor;
}

constexpr float test(usize element_count) {
    return get_value(element_count, open_addressing_load_factor_table);
}

template<float a, float b>
constexpr bool compare()
{
    constexpr float eps = 1e-8f;
    fm_assert(Math::abs(a - b) < eps);
    return true;
}

static_assert(compare< test(          0), 0.80f >());
static_assert(compare< test(         32), 0.80f >());
static_assert(compare< test(         33), 0.75f >());
static_assert(compare< test(        250), 0.75f >());
static_assert(compare< test(        251), 0.70f >());
static_assert(compare< test( 90'000'000), 0.40f >());
static_assert(compare< test(100'000'000), 0.40f >());
static_assert(compare< test(100'000'001), 0.40f >());
static_assert(compare< test((usize)-1),   0.40f >());

} // namespace

float open_addressing_load_factor(usize element_count) {
    auto ret = get_value(element_count, open_addressing_load_factor_table);
    //DBG << "open" << ret;
    return ret;
}

float separate_chaining_load_factor(usize element_count) {
    auto ret = get_value(element_count, separate_chaining_load_factor_table);
    //DBG << "chaining" << ret;
    return ret;
}

} // namespace floormat::Hash
