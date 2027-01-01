#include "app.hpp"
#include "saved-fields.hpp"
#include <initializer_list>

namespace floormat::Test {

namespace {

using namespace floormat::saved_fields_test;

static_assert(saved_field_index<u16>{"Renderable.delta"}.value() == 2);
static_assert(saved_field_index<u32>{"Renderable.delta"}.value() == 3);
static_assert(saved_field_index<u32>{RuntimeInit, "Renderable.delta"_s}.value() == 3);
static_assert(!saved_field_index<u16>{RuntimeInit, "Renderable.dleta"_s}.is_listed());
static_assert(!saved_field_index<u8>{RuntimeInit, "Renderable.delta"_s}.is_listed());

} // namespace

void test_saved_fields()
{
    const float speed = 2.5f;
    const u8 flags = 7;
    const u16 old_delta = 1031;
    const u32 delta = 131'101;
    const saved_fields fields{{&speed, &flags, &old_delta, &delta}};

    fm_assert(fields.get<float>("Critter.speed") == speed);
    fm_assert(fields.get<u8>("Light.flags") == flags);
    fm_assert(fields.get<u16>("Renderable.delta") == old_delta);
    fm_assert(fields.get<u32>("Renderable.delta") == delta);

    for (StringView name : {"Renderable.delta"_s, "Critter.speed"_s, "Renderable.dleta"_s})
    {
        const saved_field_index<u32> i{RuntimeInit, name};
        fm_assert(i.is_listed() == (name == "Renderable.delta"_s));
        if (i.is_listed())
            fm_assert(fields.get<u32>({RuntimeInit, name}) == delta);
    }
}

} // namespace floormat::Test
