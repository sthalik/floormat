#include "app.hpp"
#include "definition-error.hpp"
#include "src/wall-atlas.hpp"
#include "serialize/wall-atlas.hpp"
#include "loader/loader.hpp"
#include "loader/wall-cell.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/path.hpp"
#include <cr/String.h>

namespace floormat::Wall::detail {


namespace {

constexpr auto path = "test/sexp/wall-atlas.sexp"_s, temp_filename = "test/test-wall-atlas.sexp"_s;

void test_read_groups()
{
    const auto atlas = wall_atlas_def::deserialize(path);
    fm_assert(atlas.header.name == "foo"_s);
    fm_assert(atlas.header.depth == 42);
    fm_assert(atlas.header.passability == pass_mode::shoot_through);
    fm_assert(atlas.frames.size() == 3);
    fm_assert(atlas.direction_mask[(usize)Direction_::N]);
    fm_assert(atlas.direction_mask[(usize)Direction_::W]);

    auto idx = atlas.direction_map[(usize)Direction_::W];
    fm_assert(idx);
    const auto& dir = atlas.direction_array[idx.val];
    fm_assert(is_direction_defined(dir));
    fm_assert(dir.wall.pixel_size   == Vector2ui{42, 192}                 );
    fm_assert(dir.wall.mirrored     == true                               );
    fm_assert(dir.side.pixel_size   == Vector2ui{42, 192}                 );
    fm_assert(dir.top.pixel_size    == Vector2ui{42, 192}                 );
    fm_assert(dir.corner.index == 2);
    fm_assert(dir.corner.count == 1);
}

void test_from_rotation()
{
    auto atlas = wall_atlas_def::deserialize(path);
    auto DAI_n = atlas.direction_map[(usize)Direction_::N];
    auto DAI_w = atlas.direction_map[(usize)Direction_::W];
    fm_assert(DAI_n); fm_assert(DAI_w);
    const auto& D_n = atlas.direction_array[DAI_n.val];
    const auto& D_w = atlas.direction_array[DAI_w.val];
    constexpr auto null = (u8)-1;
    resolve_wall_rotations(atlas.direction_array, atlas.direction_map);
    fm_assert(D_n.top.is_defined);
    fm_assert(D_n.top.from_rotation != null);
    fm_assert(D_n.top.from_rotation != null);
    fm_assert(!D_n.corner.is_defined);
    fm_assert(D_w.top.from_rotation == null);
    fm_assert(D_w.top.is_defined);
    fm_assert(D_w.corner.is_defined);
    fm_assert(atlas.direction_array[D_n.top.from_rotation].top.count == 12);
}

[[nodiscard]] wall_atlas_def read_and_check(StringView filename)
{
    auto atlas = wall_atlas_def::deserialize(filename);

    const Info header_defaults;
    fm_assert(atlas.header.name != header_defaults.name);
    fm_assert(atlas.header.depth != header_defaults.depth);

    constexpr Frame frame_defaults;
    constexpr Group group_defaults;

    fm_assert(!atlas.frames.isEmpty());
    fm_assert(atlas.frames[0].offset != frame_defaults.offset);
    auto dir_index = atlas.direction_map[(usize)Direction_::W];
    fm_assert(dir_index);
    const auto& dir = atlas.direction_array[dir_index.val];
    fm_assert(dir.side.pixel_size != group_defaults.pixel_size);

    return atlas;
}

void test_serialize_atlas(const wall_atlas& atlas)
{
    atlas.serialize(temp_filename);
    fm_assert_equal(atlas.name(), wall_atlas_def::deserialize(temp_filename).header.name);
}

void test_expected_size()
{
    fm_assert_equal(Vector2ui{64, 192}, wall_atlas::expected_size(42, Group_::wall));
    fm_assert_equal(Vector2ui{42, 192}, wall_atlas::expected_size(42, Group_::side));
    // swapped in the definition during reading and writing, rotated counter-clockwise in atlas image file
    fm_assert_equal(Vector2ui{42, 64}, wall_atlas::expected_size(42, Group_::top));
}

void test_errors()
{
    using Test::definition_error;

    constexpr struct { StringView text, error; } cases[] = {
        { "(:name \"x\" :depth 256 :n (:wall ()))"_s, {} },
        { "(:name \"x\" :depth 257 :n (:wall ()))"_s, "file:1:1: :depth has to be from 1 to 256"_s },
        { "(:name \"x\" :depth 40000 :n (:wall ()))"_s, "file:1:1: :depth has to be from 1 to 256"_s },
        { "(:name \"x\" :depth 0 :n (:wall ()))"_s, "file:1:1: :depth has to be from 1 to 256"_s },
        { "(:name \"x\" :depth -1 :n (:wall ()))"_s, "file:1:19: expected an integer from 0 to 4294967295"_s },
        { "(:name \"x\" :depth 1)"_s, "file:1:1: neither :n nor :w has a wall"_s },
        { "(:name \"x/../y\" :depth 1 :n (:wall ()))"_s, "file:1:1: invalid atlas name 'x/../y'"_s },
        { "(:name \"x\" :depth 1 :frames 5)"_s, "file:1:29: expected a list"_s },
        { "(:name \"x\" :depth 1 :frames ((:size (1 1))))"_s, "file:1:30: missing key :offset"_s },
        { "(:name \"x\" :depth 1 :pass-mode walk)"_s, "file:1:32: invalid pass mode 'walk'"_s },
        { "(:name \"x\" :depth 1 :n (:wall 3))"_s, "file:1:31: expected a list"_s },
        { "(:name \"x\" :depth 1 :n (:wall (:tint 1)))"_s, "file:1:32: unexpected key :tint"_s },
        { "(:name \"x\" :depth 1 :n (:top (:from-rotation e)))"_s, "file:1:46: bad rotation name 'e'"_s },
        { "(:name \"x\" :depth 1 :n (:wall (:offset 0)))"_s,
          "file:1:31: :offset needs a :count above 0, and :count needs an :offset"_s },
        { "(:name \"x\" :depth 1 :n (:wall (:count 1)))"_s,
          "file:1:31: :offset needs a :count above 0, and :count needs an :offset"_s },
        { "(:name \"x\" :depth 1 :n (:wall (:offset 1048576 :count 1)))"_s, "file:1:31: :offset has to be below 1048576"_s },
    };
    for (const auto& [text, error] : cases)
        fm_assert_equal(error, StringView{definition_error<wall_atlas_def>(text)});
}

} // namespace

} // namespace floormat::Wall::detail

void floormat::Test::test_wall_atlas()
{
    using namespace floormat::Wall::detail;
    using namespace floormat::Wall;

    test_expected_size();
    test_errors();
    test_read_groups();
    test_from_rotation();
    test_serialize_atlas(*loader.invalid_wall_atlas().atlas);
    test_serialize_atlas(*loader.wall_atlas("empty"_s));

    auto a = read_and_check(path);
    a.serialize(temp_filename);
    auto b = read_and_check(temp_filename);
    fm_assert(a == b);
}
