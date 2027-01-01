#include "scenery.hpp"
#include "lisp-plist.hpp"
#include "pass-mode.hpp"
#include "compat/array-size.hpp"
#include "compat/variant.hpp"
#include "src/tile-defs.hpp"
#include "loader/scenery-cell.hpp"

namespace floormat {

static void read_value(const lisp_file& file, const lisp::item& x, scenery_type& value) noexcept(false)
{
    StringView name = file.symbol_name_of(x);
    if (name == "generic"_s)
        value = scenery_type::generic;
    else if (name == "door"_s)
        value = scenery_type::door;
    else
        file.error_at(x, "invalid scenery type '{}'", name);
}

static void read_value(const lisp_file& file, const lisp::item& x, rotation& value) noexcept(false)
{
    constexpr StringView names[] = { "n"_s, "ne"_s, "e"_s, "se"_s, "s"_s, "sw"_s, "w"_s, "nw"_s };
    static_assert(array_size(names) == (usize)rotation_COUNT);

    StringView name = file.symbol_name_of(x);
    for (u32 i = 0; i < array_size(names); i++)
        if (names[i] == name)
        {
            value = (rotation)i;
            return;
        }
    file.error_at(x, "invalid rotation '{}'", name);
}

template<typename T> static T read_subtype(lisp_plist_reader& plist) noexcept(false)
{
    T subtype;
    bool active = subtype.active, interactive = subtype.interactive;
    plist.optional_field("active"_s, active);
    plist.optional_field("interactive"_s, interactive);
    subtype.active = active;
    subtype.interactive = interactive;
    return subtype;
}

void read_value(const lisp_file& file, const lisp::item& x, scenery_cell& cell) noexcept(false)
{
    auto type = scenery_type::generic;
    auto& p = cell.proto_without_atlas;
    p.r = rotation_COUNT;

    lisp_plist_reader plist{file, x};
    plist.optional_field("name"_s, cell.name);
    plist.optional_field("type"_s, type);
    plist.required_field("atlas-name"_s, cell.atlas_name);
    plist.optional_field("rotation"_s, p.r);
    plist.optional_field("offset"_s, p.offset);
    plist.optional_field("z-offset"_s, p.z_offset);
    plist.optional_field("bbox-offset"_s, p.bbox_offset);
    plist.optional_field("bbox-size"_s, p.bbox_size);
    if (type == scenery_type::door)
    {
        p.subtype = read_subtype<door_scenery_proto>(plist);
        p.pass = pass_mode::blocked;
    }
    else
    {
        p.subtype = read_subtype<generic_scenery_proto>(plist);
        plist.optional_field("frame"_s, p.frame);
        plist.optional_field("pass-mode"_s, p.pass);
    }
    plist.check_unknown_keys();

    const auto offset = Vector2i(p.offset);
    if ((offset < -half_tile<Vector2i>).any() || (offset >= half_tile<Vector2i>).any())
        file.error_at(x, ":offset has to be from {} to {}", -half_tile<i32>, half_tile<i32> - 1);
    if (p.z_offset >= tile_size_z)
        file.error_at(x, ":z-offset has to be below {}", tile_size_z);
    if (!cell.name)
        cell.name = cell.atlas_name;
}

} // namespace floormat
