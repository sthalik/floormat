#pragma once
#include "fixed-point.hpp"

namespace floormat::lisp {

constexpr inline u64 powers_of_ten[] = {
    1, 10, 100, 1'000, 10'000, 100'000, 1'000'000, 10'000'000, 100'000'000, 1'000'000'000, 10'000'000'000,
};
// Ten digits after the point are enough to tell any two fixed_points apart.
constexpr inline u32 max_fraction_digits = 10;

// The magnitude is whole + fraction / 10^num_fraction_digits.
struct decimal
{
    u32 whole = 0;
    u64 fraction = 0;
    u32 num_fraction_digits = 0;
    bool is_negative = false;
};

// Rounds to nearest. num_fraction_digits is at most max_fraction_digits.
constexpr decimal round_to_decimal(fixed_point x, u32 num_fraction_digits)
{
    u64 magnitude = x.magnitude(), power_of_five = 1;
    for (u32 i = 0; i < num_fraction_digits; i++)
        power_of_five *= 5;
    // 10^n / 2^32 is 5^n / 2^(32-n), and the product with 5^n fits in 64 bits.
    u32 shift = 32 - num_fraction_digits;
    u64 fraction = (u32(magnitude) * power_of_five + (u64{1} << (shift - 1))) >> shift;
    bool is_carried = fraction == powers_of_ten[num_fraction_digits];
    return {.whole = u32(magnitude >> 32) + is_carried, .fraction = is_carried ? 0 : fraction,
            .num_fraction_digits = num_fraction_digits, .is_negative = x.is_negative()};
}

// Returns the decimal with the fewest digits after the point that parse_number() reads as x.
constexpr decimal shortest_decimal(fixed_point x)
{
    for (u32 n = 0; n < max_fraction_digits; n++)
        if (auto ret = round_to_decimal(x, n);
            (u64{ret.whole} << 32) + binary_fraction(ret.fraction, powers_of_ten[n]) == x.magnitude())
            return ret;
    return round_to_decimal(x, max_fraction_digits);
}

constexpr float float_of(const decimal& x)
{
    double power = double(powers_of_ten[x.num_fraction_digits]);
    double magnitude = (x.whole * power + double(x.fraction)) / power;
    return float(x.is_negative ? -magnitude : magnitude);
}
// Returns the same float as a C++ literal when x was read from a decimal below 2^23 with at most 9 digits after
// the point. Converting x itself would round a second time, which makes 0.001 another float than 0.001f.
constexpr float float_of(fixed_point x) { return float_of(shortest_decimal(x)); }

// Returns the decimal with the fewest digits after the point that reads as x. Below 2^-9 it can read as a float
// up to 2^-32 away, because a fixed_point can't hold every float there.
constexpr decimal shortest_decimal(float x)
{
    if (x < -0x1p31f || x >= 0x1p31f)
        std::abort();
    double magnitude = x < 0 ? -double(x) : double(x);
    for (u32 n = 0; n < max_fraction_digits; n++)
    {
        u64 digits = u64(magnitude * double(powers_of_ten[n]) + .5);
        decimal ret{.whole = u32(digits / powers_of_ten[n]), .fraction = digits % powers_of_ten[n],
                    .num_fraction_digits = n, .is_negative = x < 0};
        if (float_of(ret) == x)
            return ret;
    }
    return shortest_decimal(fixed_point::from_magnitude(u64(magnitude * 0x1p32 + .5), x < 0));
}

} // namespace floormat::lisp
