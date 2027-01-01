#include "wall-atlas.hpp"
#include "lisp-plist.hpp"
#include "pass-mode.hpp"
#include "compat/array-size.hpp"
#include "compat/equal.hpp"
#include "compat/exception.hpp"
#include "compat/zip.hpp"
#include "loader/loader.hpp"
#include <cr/GrowableArray.h>

namespace floormat::Wall {

namespace {

// Group's bit-fields can't be passed to visit_fields() by reference.
struct group_fields
{
    u32 offset = (u32)-1, count = 0;
    Vector2ui pixel_size;
    bool mirrored = false;
    Direction_ from_rotation = Direction_::COUNT;
};

template<maybe_const<group_fields> T, typename F> void visit_fields(T& x, F& f)
{
    f.optional_field("offset"_s, x.offset, (u32)-1);
    f.optional_field("count"_s, x.count);
    f.optional_field("pixel-size"_s, x.pixel_size);
    f.optional_field("mirrored"_s, x.mirrored);
    f.optional_field("from-rotation"_s, x.from_rotation, Direction_::COUNT);
}

} // namespace

template<maybe_const<Frame> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("offset"_s, x.offset);
    f.required_field("size"_s, x.size);
}

template<maybe_const<Info> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("name"_s, x.name);
    f.required_field("depth"_s, x.depth);
    f.optional_field("pass-mode"_s, x.passability, Info{}.passability);
}

static void read_value(const lisp_file& file, const lisp::item& x, Direction_& dir)
{
    StringView name = file.symbol_name_of(x);
    for (auto [dir_name, value] : wall_atlas::directions)
        if (dir_name == name)
        {
            dir = value;
            return;
        }
    file.error_at(x, "bad rotation name '{}'", name);
}

static void write_value(lisp::writer& writer, Direction_ dir)
{
    writer.write_symbol(direction_index_to_name((usize)dir));
}

static void read_value(const lisp_file& file, const lisp::item& x, Group& group)
{
    group_fields fields;
    read_value(file, x, fields);
    bool has_offset = fields.offset != (u32)-1;
    if (has_offset != (fields.count != 0))
        file.error_at(x, ":offset needs a :count above 0, and :count needs an :offset");
    if (has_offset && fields.offset >= 1 << 20)
        file.error_at(x, ":offset has to be below {}", 1 << 20);
    group = {
        .index = fields.offset, .count = fields.count, .pixel_size = fields.pixel_size,
        .from_rotation = fields.from_rotation == Direction_::COUNT ? (u8)-1 : (u8)fields.from_rotation,
        .mirrored = fields.mirrored, .is_defined = true,
    };
}

static void write_value(lisp::writer& writer, const Group& group)
{
    floormat::write_value(writer, group_fields {
        .offset = group.index, .count = group.count, .pixel_size = group.pixel_size, .mirrored = group.mirrored,
        .from_rotation = group.from_rotation == (u8)-1 ? Direction_::COUNT : (Direction_)group.from_rotation,
    });
}

static void read_value(const lisp_file& file, const lisp::item& x, Direction& dir)
{
    lisp_plist_reader plist{file, x};
    for (auto [name, member, _] : Direction::groups)
        plist.optional_field(name, dir.*member);
    plist.check_unknown_keys();
    dir.top.pixel_size = dir.top.pixel_size.flipped();
}

static void write_value(lisp::writer& writer, const Direction& dir)
{
    writer.begin_list();
    for (auto [name, member, tag] : Direction::groups)
        if (Group group = dir.*member; group.is_defined)
        {
            if (tag == Group_::top)
                group.pixel_size = group.pixel_size.flipped();
            writer.write_keyword(name);
            write_value(writer, group);
        }
    writer.end_list();
}

bool detail::is_direction_defined(const Direction& dir)
{
    for (auto [_, ptr, _] : Direction::groups)
    {
        const auto& group = dir.*ptr;
        if (group.is_defined)
            return true;
    }
    return false;
}

} // namespace floormat::Wall

namespace floormat {

using namespace floormat::Wall;
using namespace floormat::Wall::detail;

void read_value(const lisp_file& file, const lisp::item& x, wall_atlas_def& atlas) noexcept(false)
{
    lisp_plist_reader plist{file, x};
    visit_fields(atlas.header, plist);
    plist.optional_field("frames"_s, atlas.frames);
    arrayReserve(atlas.direction_array, Direction_COUNT);
    for (auto [name, dir] : wall_atlas::directions)
    {
        Direction direction;
        plist.optional_field(name, direction);
        if (is_direction_defined(direction))
        {
            atlas.direction_mask[(usize)dir] = true;
            atlas.direction_map[(usize)dir] = {.val = (u8)atlas.direction_array.size()};
            arrayAppend(atlas.direction_array, direction);
        }
    }
    plist.check_unknown_keys();

    if (!loader.check_atlas_name(atlas.header.name))
        file.error_at(x, "invalid atlas name '{}'", atlas.header.name);
    // a deeper wall reaches past chunk_collision_bounds
    if (atlas.header.depth == 0 || atlas.header.depth > 0x100)
        file.error_at(x, ":depth has to be from 1 to {}", 0x100);
    if (atlas.direction_array.isEmpty())
        file.error_at(x, "neither :n nor :w has a wall");
}

bool wall_atlas_def::operator==(const wall_atlas_def& other) const noexcept
{
    if (header != other.header)
        return false;
    if (direction_array.size() != other.direction_array.size())
        return false;
    for (auto [i1, i2] : zip(direction_map, other.direction_map))
    {
        if (!i1 != !i2)
            return false;
        if (i1)
        {
            fm_assert(i1.val < direction_array.size());
            fm_assert(i2.val < other.direction_array.size());
            if (direction_array[i1.val] != other.direction_array[i2.val])
                return false;
        }
    }
    return equal(frames, other.frames);
}

wall_atlas_def wall_atlas_def::deserialize(StringView filename)
{
    return lisp_helper::from_lisp<wall_atlas_def>(filename);
}

void wall_atlas_def::serialize(StringView filename, const Info& header,
                               ArrayView<const Frame> frames,
                               ArrayView<const Direction> dir_array,
                               std::array<DirArrayIndex, Direction_COUNT> dir_map)
{
    lisp::writer writer;
    writer.begin_list();
    lisp_plist_writer plist{writer};
    visit_fields(header, plist);
    for (auto [name, dir] : wall_atlas::directions)
        if (auto i = dir_map[(usize)dir]; i && is_direction_defined(dir_array[i.val]))
            plist.required_field(name, dir_array[i.val]);
    plist.optional_field("frames"_s, frames);
    writer.end_list();
    lisp_helper::write_file(writer, filename);
}

void wall_atlas_def::serialize(StringView filename) const
{
    serialize(filename, header, frames, direction_array, direction_map);
}

void wall_atlas::serialize(StringView filename) const
{
    return wall_atlas_def::serialize(filename, _info, _frame_array, _dir_array, _direction_map);
}

} // namespace floormat
