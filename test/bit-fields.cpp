#include "app.hpp"
#include "compat/assert.hpp"
#include "ecs/bit-fields.hpp"
#include "src/light-falloff.hpp"
#include <array>
#include <cr/StringView.h>

namespace floormat::Test {

namespace {

struct three_fields
{
    light_falloff falloff : 2 = light_falloff::quadratic;
    bool enabled          : 1 = true;
    u8 level              : 5 = 0;

    static consteval auto bit_field_names() { return std::array{ "falloff"_s, "enabled"_s, "level"_s }; }
};

struct two_fields
{
    bool active      : 1;
    bool interactive : 1;

    static consteval auto bit_field_names() { return std::array{ "active"_s, "interactive"_s }; }
};

struct whole_byte
{
    u8 value;

    static consteval auto bit_field_names() { return std::array{ "value"_s }; }
};

struct unnamed_field
{
    bool a : 1;
    bool b : 1;

    static consteval auto bit_field_names() { return std::array{ "a"_s }; }
};

static_assert(!detail::bit_fields::has_name_for_each_bit_field<unnamed_field>());

static_assert(bit_fields_to_byte(three_fields{}) == 0b00000'1'10);
static_assert(bit_fields_to_byte(three_fields{.falloff = light_falloff::constant, .enabled = false, .level = 31}) ==
              0b11111'0'01);
static_assert(bit_fields_to_byte(two_fields{.active = false, .interactive = true}) == 0b10);
static_assert(bit_fields_to_byte(whole_byte{200}) == 200);

static_assert(bit_fields_from_byte<three_fields>(0b10110'0'01).falloff == light_falloff::constant);
static_assert(!bit_fields_from_byte<three_fields>(0b10110'0'01).enabled);
static_assert(bit_fields_from_byte<three_fields>(0b10110'0'01).level == 0b10110);

template<typename T>
void test_round_trip(u8 used_bits)
{
    for (u32 byte = 0; byte < 256; byte++)
        fm_assert(bit_fields_to_byte(bit_fields_from_byte<T>((u8)byte)) == (byte & used_bits));
}

} // namespace

void test_bit_fields()
{
    test_round_trip<three_fields>(0b11111111);
    test_round_trip<two_fields>(0b11);
    test_round_trip<whole_byte>(0b11111111);
}

} // namespace floormat::Test
