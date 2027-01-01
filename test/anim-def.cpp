#include "app.hpp"
#include "definition-error.hpp"
#include "serialize/anim.hpp"
#include "compat/path.hpp"
#include <cr/StringIterable.h>

namespace floormat::Test {

namespace {

constexpr auto door_text = R"(; the closing door
(:object-name "door" :anim-name "close" :pixel-size (3809 507) :scale (:width 86)
 :nframes 2 :fps 24 :action-frame 16 :action-frame-2 3 :ambient 0.23 :light-coefficient 17.5
 :groups ((:name "n" :ground (951 556) :offset (0 -32 0) :depth-offset (-64 0)
           :frames ((:ground (23 145) :size (86 150))
                    (:ground (-1 2) :offset (86 0) :size (1 2))))
          (:name "e" :mirror-from "n" :z-offset (1 -2)))))"_s;

void check_door(const anim_def& def)
{
    fm_assert(def.object_name == "door"_s);
    fm_assert(def.anim_name == "close"_s);
    fm_assert(def.pixel_size == Vector2ui{3809, 507});
    fm_assert(def.scale.type == anim_scale_type::fixed);
    fm_assert(def.scale.f.width_or_height == 86);
    fm_assert(def.scale.f.is_width);
    fm_assert(def.nframes == 2);
    fm_assert(def.fps == 24);
    fm_assert(def.action_frame == 16);
    fm_assert(def.action_frame2 == 3);
    fm_assert(def.ambient == 0.23f);
    fm_assert(def.light_coefficient == 17.5f);
    fm_assert(def.groups.size() == 2);

    const auto& n = def.groups[0];
    fm_assert(n.name == "n"_s);
    fm_assert(n.mirror_from.isEmpty());
    fm_assert(n.ground == Vector2ui{951, 556});
    fm_assert(n.offset == Vector3b{0, -32, 0});
    fm_assert(n.depth_offset == Vector2s{-64, 0});
    fm_assert(n.z_offset == Vector2s{});
    fm_assert(n.frames.size() == 2);
    fm_assert(n.frames[0].ground == Vector2i{23, 145});
    fm_assert(n.frames[0].offset == Vector2ui{});
    fm_assert(n.frames[0].size == Vector2ui{86, 150});
    fm_assert(n.frames[1].ground == Vector2i{-1, 2});
    fm_assert(n.frames[1].offset == Vector2ui{86, 0});
    fm_assert(n.frames[1].size == Vector2ui{1, 2});

    const auto& e = def.groups[1];
    fm_assert(e.name == "e"_s);
    fm_assert(e.mirror_from == "n"_s);
    fm_assert(e.z_offset == Vector2s{1, -2});
    fm_assert(e.frames.isEmpty());
}

void test_round_trip()
{
    const auto filename = Path::join("test"_s, "test-anim-def.sexp"_s);
    const auto def = lisp_helper::from_lisp<anim_def>(lisp_file{"door"_s, door_text});
    check_door(def);
    lisp_helper::to_lisp(def, filename);
    check_door(lisp_helper::from_lisp<anim_def>(filename));
}

String text_with_scale(StringView scale)
{
    return ""_s.join({"(:object-name \"x\" :groups ((:name \"n\")) :scale "_s, scale, ")"_s});
}

void test_scale()
{
    const auto read_scale = [](StringView scale) {
        return lisp_helper::from_lisp<anim_def>(lisp_file{"scale"_s, text_with_scale(scale)}).scale;
    };
    const auto factor = read_scale("(:factor 0.38)"_s);
    fm_assert(factor.type == anim_scale_type::ratio);
    fm_assert(factor.r.f == 0.38f);
    const auto height = read_scale("(:height 180)"_s);
    fm_assert(height.type == anim_scale_type::fixed);
    fm_assert(height.f.width_or_height == 180);
    fm_assert(!height.f.is_width);

    for (auto scale : {"(:factor 0)"_s, "(:factor 1.5)"_s, "(:factor -1)"_s, "(:width 0)"_s, "(:height 0)"_s})
        fm_assert_equal("file:1:48: expected a :factor above 0 and up to 1, or a :width or :height above 0"_s,
                        StringView{definition_error<anim_def>(text_with_scale(scale))});
    for (auto scale : {"()"_s, "(:width 1 :height 1)"_s})
        fm_assert_equal("file:1:48: expected one of :factor, :width and :height"_s,
                        StringView{definition_error<anim_def>(text_with_scale(scale))});
}

String text_with_light(StringView light)
{
    return ""_s.join({"(:object-name \"x\" :groups ((:name \"n\")) :scale (:factor 1) "_s, light, ")"_s});
}

void test_light()
{
    const auto read_light = [](StringView light) {
        return lisp_helper::from_lisp<anim_def>(lisp_file{"light"_s, text_with_light(light)});
    };
    const auto defaults = read_light(""_s), max = read_light(":ambient 1 :light-coefficient 1000"_s);
    fm_assert(defaults.ambient == 0 && defaults.light_coefficient == 1);
    fm_assert(max.ambient == 1 && max.light_coefficient == 1000);

    for (auto light : {":ambient -0.25"_s, ":ambient 1.25"_s})
        fm_assert_equal("file:1:1: expected :ambient from 0 to 1"_s,
                        StringView{definition_error<anim_def>(text_with_light(light))});
    for (auto light : {":light-coefficient -0.25"_s, ":light-coefficient 1000.25"_s})
        fm_assert_equal("file:1:1: expected :light-coefficient from 0 to 1000"_s,
                        StringView{definition_error<anim_def>(text_with_light(light))});
}

void test_errors()
{
    constexpr struct { StringView text, error; } cases[] = {
        { ""_s, "file: expected one list in the file, found 0 items"_s },
        { "() ()"_s, "file: expected one list in the file, found 2 items"_s },
        { "door"_s, "file:1:1: expected a list"_s },
        { "(:object-name \"x\" . 1)"_s, "file:1:1: expected a list"_s },
        { "(:object-name)"_s, "file:1:2: :object-name has no value"_s },
        { "(object-name \"x\")"_s, "file:1:2: expected a :key"_s },
        { "(:object-name \"x\"\n :scale (:factor 1))"_s, "file:1:1: missing key :groups"_s },
        { "(:object-name \"x\" :scale (:factor 1)\n :groups ())"_s, "file:2:10: :groups can't be empty"_s },
        { "(:object-name \"\")"_s, "file:1:15: :object-name can't be empty"_s },
        { "(:object-name x)"_s, "file:1:15: expected a string"_s },
        { "(:object-name \"x\"\n :object-name \"y\")"_s, "file:2:2: duplicate key :object-name"_s },
        { "(:object-name \"x\" :scale (:factor 1)\n :groups ((:name \"n\" :z_offset (0 0))))"_s,
          "file:2:22: unexpected key :z_offset"_s },
        { "(:object-name \"x\" :scale (:factor 1)\n :groups ((:name \"n\" :mirror-from \"w\" :frames ())))"_s,
          "file:2:39: unexpected key :frames"_s },
        { "(:object-name \"x\" :scale (:factor 1)\n :groups ((:name \"n\" :offset (0 0 128))))"_s,
          "file:2:35: expected an integer from -128 to 127"_s },
        { "(:object-name \"x\" :pixel-size (1 2 3))"_s, "file:1:31: expected a list of 2 numbers, found 3 items"_s },
        { "(:object-name \"x\" :pixel-size (1 2.5))"_s, "file:1:34: expected an integer from 0 to 4294967295"_s },
        { "(:object-name \"x\" :pixel-size (1 \"2\"))"_s, "file:1:34: expected an integer from 0 to 4294967295"_s },
    };
    for (const auto& [text, error] : cases)
        fm_assert_equal(error, StringView{definition_error<anim_def>(text)});
    fm_assert(!definition_error<anim_def>("(:object-name \"x\""_s).isEmpty());
}

} // namespace

void test_anim_def()
{
    test_round_trip();
    test_scale();
    test_light();
    test_errors();
}

} // namespace floormat::Test
