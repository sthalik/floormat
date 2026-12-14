#include "wall-cell.hpp"
#include "loader.hpp"
#include "compat/exception.hpp"
#include "compat/borrowed-ptr.h"
#include "serialize/json-helper.hpp"
#include "serialize/corrade-string.hpp"
#include "serialize/corrade-array.hpp"
#include "compat/slab-allocator.inl"
#include <cr/Array.h>

namespace floormat {


[[maybe_unused]] static void from_json(const nlohmann_json& j, wall_cell& val)
{
    val = { .atlas = {}, .name = j["name"], };
    fm_soft_assert(loader.check_atlas_name(val.name));
}

[[maybe_unused]] static void to_json(nlohmann_json& j, const wall_cell& val)
{
    j["name"] = val.name;
}

Array<wall_cell> wall_cell::load_atlases_from_json()
{
    char buf[fm_FILENAME_MAX];
    auto s = loader.make_atlas_path(buf, loader.WALL_TILESET_PATH, "walls.json"_s);
    return {json_helper::from_json<Array<wall_cell>>(s)};
}

} // namespace floormat

namespace floormat::detail::loader {

} // namespace floormat::detail::loader
