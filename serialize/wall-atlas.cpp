#include "wall-atlas.hpp"
#include "magnum-vector.hpp"
#include "corrade-string.hpp"
#include "pass-mode.hpp"
#include "json-helper.hpp"
#include "corrade-array.hpp"
#include "compat/exception.hpp"
#include "compat/array-size.hpp"
#include "compat/count-if.hpp"
#include "compat/enumerate.hpp"
#include "compat/equal.hpp"
#include "compat/zip.hpp"
#include "loader/loader.hpp"
#include "compat/slab-allocator.inl"
#include <string_view>
#include <cr/ArrayViewStl.h>
#include <cr/StringStl.h>
#include <cr/StringStlView.h>
#include <mg/ImageView.h>
#include <mg/ImageData.h>
#include <nlohmann/json.hpp>

namespace floormat::Wall {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Frame, offset, size)
} // namespace floormat::Wall

namespace nlohmann {

using floormat::Wall::Frame;

template<>
struct adl_serializer<floormat::Wall::Frame> {
    static void to_json(floormat::nlohmann_json& j, const Frame& val);
    static void from_json(const floormat::nlohmann_json& j, Frame& val);
};

void adl_serializer<Frame>::to_json(floormat::nlohmann_json& j, const Frame& x) { using nlohmann::to_json; to_json(j, x); }
void adl_serializer<Frame>::from_json(const floormat::nlohmann_json& j, Frame& x) { using nlohmann::from_json; from_json(j, x); }

} // namespace nlohmann

namespace floormat {

using namespace floormat::Wall;
using namespace floormat::Wall::detail;

namespace {

struct direction_triple
{
    Array<Direction> array;
    std::array<DirArrayIndex, Direction_COUNT> map;
    std::array<bool, Direction_COUNT> mask;
};

direction_triple read_all_directions(const nlohmann_json& jroot)
{
    const u32 count =
        count_if(wall_atlas::directions, [&](const auto& d) { return jroot.contains(std::string_view{d.name}); });
    direction_triple ret = { Array<Direction>{ValueInit, count}, {}, {}, };
    auto& [array, map, mask] = ret;
    u8 pos = 0;
    for (const auto& [i, d] : enumerate(wall_atlas::directions))
    {
        if (jroot.contains(std::string_view{d.name}))
        {
            mask[i] = true;
            map[i] = {.val = pos};
            array[pos++] = read_direction_metadata(jroot, d.direction);
        }
    }
    return ret;
}

} // namespace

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
    wall_atlas_def atlas;

    const auto jroot = json_helper::from_json_(filename);
    atlas.header = read_info_header(jroot);
    fm_soft_assert(loader.check_atlas_name(atlas.header.name));
    atlas.frames = read_all_frames(jroot);
    auto [dirs, dir_indexes, mask] = read_all_directions(jroot);
    fm_soft_assert(!dirs.isEmpty());
    fm_soft_assert(dir_indexes != std::array<Wall::DirArrayIndex, Direction_COUNT>{});
    atlas.direction_array = move(dirs);
    atlas.direction_map = dir_indexes;
    atlas.direction_mask = mask;

    return atlas;
}

void wall_atlas_def::serialize(StringView filename, const Info& header,
                               ArrayView<const Frame> frames,
                               ArrayView<const Direction> dir_array,
                               std::array<DirArrayIndex, Direction_COUNT> dir_map)
{
    auto jroot = nlohmann_json{};

    write_info_header(jroot, header);
    write_all_frames(jroot, frames);

    for (const auto [name_, dir] : wall_atlas::directions)
        if (auto idx = dir_map[(usize)dir])
        {
            const auto& dir = dir_array[idx.val];
            if (is_direction_defined(dir))
            {
                std::string_view name = {name_.data(), name_.size()};
                write_direction_metadata(jroot[name], dir);
            }
        }

    json_helper::to_json_(jroot, filename);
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

namespace floormat::Wall::detail {

Array<Frame> read_all_frames(const nlohmann_json& jroot)
{
    if (!jroot.contains("frames"))
        return {};

    Array<Frame> frames;
    const auto& jframes = jroot["frames"];

    fm_soft_assert(jframes.is_array());
    const auto sz = jframes.size();
    frames = Array<Frame>{ValueInit, sz};

    for (auto i = 0uz; i < sz; i++)
    {
        const auto& jframe = jframes[i];
        fm_soft_assert(jframe.is_object());
        frames[i] = jframe;
    }

    return frames;
}

bool is_direction_defined(const Direction& dir)
{
    for (auto [str, ptr, tag] : Direction::groups)
    {
        const auto& group = dir.*ptr;
        if (group.is_defined)
            return true;
    }
    return false;
}

// todo add test on dummy files that generates 100% coverage on the j.contains() blocks!

Group read_group_metadata(const nlohmann_json& jgroup)
{
    fm_soft_assert(jgroup.is_object());
    Group val;

    {
        int count = 0, index = -1;
        bool has_count = jgroup.contains("count") && (count = jgroup["count"]) != 0,
             has_index = jgroup.contains("offset") && (index = jgroup["offset"]) != -1;
        fm_soft_assert(has_count == has_index);
        fm_soft_assert(!has_index || index >= 0 && index < 1 << 20);
        fm_soft_assert(count >= 0);
        if (has_count)
        {
            val.index = (u32)index;
            val.count = (u32)count;
        }
    }

    if (jgroup.contains("pixel-size"))
        val.pixel_size = jgroup["pixel-size"];
    if (jgroup.contains("mirrored"))
        val.mirrored = !!jgroup["mirrored"];
    if (jgroup.contains("from-rotation") && !jgroup["from-rotation"].is_null())
        val.from_rotation = direction_index_from_name(jgroup["from-rotation"]);

    val.is_defined = true;
    return val;
}

Direction read_direction_metadata(const nlohmann_json& jroot, Direction_ dir)
{
    const auto sʹ = direction_index_to_name((usize)dir);
    fm_assert(sʹ.size() == 1);
    std::string_view s = {sʹ.data(), sʹ.size()};
    fm_assert(s.size() == 1);
    if (!jroot.contains(s))
        return {};
    const auto& jdir = jroot[s];

    Direction val;

    for (auto [name, memfn, tag] : Direction::groups)
    {
        std::string_view s = {name.data(), name.size()};
        if (!jdir.contains(s))
            continue;
        val.*memfn = read_group_metadata(jdir[s]);
    }

    val.top.pixel_size = val.top.pixel_size.flipped();

    return val;
}

Info read_info_header(const nlohmann_json& jroot)
{
    fm_soft_assert(jroot.contains(("name")));
    fm_soft_assert(jroot.contains(("depth")));
    // read signed first to catch nlohmann's negative→huge-unsigned wrap, as in serialize/anim.cpp
    const i64 d = jroot["depth"];
    // a deeper wall reaches past chunk_collision_bounds
    fm_soft_assert(d > 0 && d <= 0x100);
    Info val = {std::string{jroot["name"]}, (unsigned)d};
    if (jroot.contains("pass-mode"))
        val.passability = jroot["pass-mode"];
    return val;
}

void write_all_frames(nlohmann_json& jroot, ArrayView<const Frame> array)
{
    auto jframes = nlohmann_json{};
    for (const Frame& frame : array)
    {
        nlohmann_json jframe = frame;
        jframes.push_back(move(jframe));
    }
    jroot["frames"] = move(jframes);
}

void write_group_metadata(nlohmann_json& jgroup, const Group& val)
{
    fm_assert(jgroup.is_null());
    fm_assert(val.is_defined);

    if (val.index != (u32)-1)
        jgroup["offset"] = val.index;
    else
        jgroup["offset"] = -1;

    jgroup["count"] = val.count;
    jgroup["pixel-size"] = val.pixel_size;
    jgroup["mirrored"] = val.mirrored;
    if (val.from_rotation != (u8 )-1)
        jgroup["from-rotation"] = direction_index_to_name(val.from_rotation);
}

void write_direction_metadata(nlohmann_json& jdir, const Direction& dir)
{
    for (auto [name, memfn, tag] : Direction::groups)
    {
        const auto& group = dir.*memfn;
        if (!group.is_defined)
            continue;
        std::string_view s = {name.data(), name.size()};
        write_group_metadata(jdir[s], group);
    }
    if (jdir.contains("top"))
    {
        nlohmann_json& top = jdir["top"];
        Vector2i vec = top["pixel-size"];
        top["pixel-size"] = vec.flipped();
    }
}

void write_all_directions(nlohmann_json& jroot, const wall_atlas& a)
{
    for (auto [name, i] : wall_atlas::directions)
    {
        if (const auto* dir = a.direction((usize)i))
        {
            auto jdir = nlohmann_json{};
            write_direction_metadata(jdir, *dir);
            jroot[std::string_view{name}] = move(jdir);
        }
    }
}

void write_info_header(nlohmann_json& jroot, const Info& info)
{
    jroot["name"] = info.name;
    jroot["depth"] = info.depth;
    jroot["pass-mode"] = info.passability;
}

} // namespace floormat::Wall::detail
