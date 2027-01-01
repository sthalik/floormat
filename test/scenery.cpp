#include "app.hpp"
#include "definition-error.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/nanosecond.hpp"
#include "compat/variant.hpp"
#include "src/anim-atlas.hpp"
#include "src/anim.hpp"
#include "src/scenery-proto.hpp"
#include "src/scenery.hpp"
#include "src/world.hpp"
#include "serialize/scenery.hpp"
#include "loader/loader.hpp"
#include "loader/anim-cell.hpp"
#include "loader/scenery-cell.hpp"

namespace floormat::Test {

namespace {

scenery_proto read_scenery(StringView text)
{
    const auto cell = lisp_helper::from_lisp<scenery_cell>(lisp_file{"file"_s, text});
    return loader.get_scenery(cell.name, cell);
}

void test_scenery_defaults()
{
    const auto p = read_scenery("(:atlas-name \"table\")"_s);
    const scenery_proto default_proto;
    fm_assert(p.atlas == loader.anim_atlas("table"_s, loader.SCENERY_PATH));
    fm_assert(p.scenery_type() == scenery_type::generic);
    fm_assert(p.type == object_type::scenery);
    fm_assert(p.r == p.atlas->first_rotation());
    fm_assert(p.frame == 0);
    fm_assert(p.pass == default_proto.pass);
    fm_assert(p.offset == Vector2b{});
    fm_assert(p.z_offset == 0);
    fm_assert(p.bbox_offset == Vector2b{});
    fm_assert(p.bbox_size == default_proto.bbox_size);
}

void test_scenery_fields()
{
    const auto p = read_scenery(R"((:name "bench" :type generic :atlas-name "furniture/bench1" :rotation w :frame 0
                                    :pass-mode shoot-through :offset (-32 31) :z-offset 191
                                    :bbox-offset (-3 5) :bbox-size (63 25) :active #t :interactive #t))"_s);
    fm_assert(p.atlas == loader.anim_atlas("furniture/bench1"_s, loader.SCENERY_PATH));
    fm_assert(p.r == rotation::W);
    fm_assert(p.pass == pass_mode::shoot_through);
    fm_assert(p.offset == Vector2b(-32, 31));
    fm_assert(p.z_offset == 191);
    fm_assert(p.bbox_offset == Vector2b(-3, 5));
    fm_assert(p.bbox_size == Vector2ub(63, 25));
    const auto* subtype = p.subtype.get_if<generic_scenery_proto>();
    fm_assert(subtype);
    fm_assert(subtype->active && subtype->interactive);
}

void test_scenery_door_starts_closed()
{
    const auto p = read_scenery("(:type door :atlas-name \"door-close\")"_s);
    fm_assert(p.scenery_type() == scenery_type::door);
    fm_assert(p.pass == pass_mode::blocked);
    fm_assert(p.frame == p.atlas->group(p.r).frames.size()-1);
    const auto* subtype = p.subtype.get_if<door_scenery_proto>();
    fm_assert(subtype);
    fm_assert(!subtype->active && subtype->interactive && !subtype->closing);
}

void test_scenery_errors()
{
    constexpr struct { StringView text, error; } cases[] = {
        { "(:name \"x\")"_s, "file:1:1: missing key :atlas-name"_s },
        { "(:atlas-name \"\")"_s, "file:1:14: :atlas-name can't be empty"_s },
        { "(:atlas-name \"x\" :type none)"_s, "file:1:24: invalid scenery type 'none'"_s },
        { "(:atlas-name \"x\" :rotation up)"_s, "file:1:28: invalid rotation 'up'"_s },
        { "(:atlas-name \"x\" :offset (32 0))"_s, "file:1:1: :offset has to be from -32 to 31"_s },
        { "(:atlas-name \"x\" :offset (0 -33))"_s, "file:1:1: :offset has to be from -32 to 31"_s },
        { "(:atlas-name \"x\" :z-offset 192)"_s, "file:1:1: :z-offset has to be below 192"_s },
        { "(:atlas-name \"x\" :bbox-size (256 1))"_s, "file:1:30: expected an integer from 0 to 255"_s },
        { "(:atlas-name \"x\" :type door :pass-mode pass)"_s, "file:1:29: unexpected key :pass-mode"_s },
        { "(:atlas-name \"x\" :type door :frame 1)"_s, "file:1:29: unexpected key :frame"_s },
    };
    for (const auto& [text, error] : cases)
        fm_assert_equal(error, StringView{definition_error<scenery_cell>(text)});
}

void test_scenery_door_fps_zero()
{
    auto w = world();
    auto proto = loader.scenery("door1");
    proto.atlas = loader.anim_atlas("test-8x8", loader.ANIM_PATH);
    proto.frame = 0;
    const auto eʹ = w.make_scenery(w.make_id(), {{0, 0, 0}, {8, 8}}, move(proto));
    fm_assert(eʹ->scenery_type() == scenery_type::door);
    auto& e = static_cast<door_scenery&>(*eʹ);
    e.active = true;
    auto index = e.index();
    e.update(eʹ, index, Second);
    fm_assert(e.frame == 0 && e.active);

    e.active = false;
    fm_assert(e.activate(index));
    fm_assert(e.frame == 0 && e.active);
}

void test_scenery_door_placeholder()
{
    auto w = world();
    auto proto = loader.scenery("door1");
    proto.atlas = loader.make_placeholder_anim_atlas(loader.INVALID, {.fps = 30, .nframes = 2});
    proto.frame = 1;
    proto.pass = pass_mode::blocked;
    const auto eʹ = w.make_scenery(w.make_id(), {{0, 0, 0}, {8, 8}}, move(proto));
    fm_assert(eʹ->scenery_type() == scenery_type::door);
    auto& e = static_cast<door_scenery&>(*eʹ);
    fm_assert(e.is_dynamic());
    auto index = e.index();

    fm_assert(e.activate(index));
    e.update(eʹ, index, Second);
    fm_assert(e.frame == 0 && e.pass == pass_mode::pass && !e.active);

    fm_assert(e.activate(index));
    e.update(eʹ, index, Second);
    fm_assert(e.frame == 1 && e.pass == pass_mode::blocked && !e.active);
}

} // namespace

void test_scenery()
{
    test_scenery_defaults();
    test_scenery_fields();
    test_scenery_door_starts_closed();
    test_scenery_errors();
    test_scenery_door_fps_zero();
    test_scenery_door_placeholder();
}

} // namespace floormat::Test
