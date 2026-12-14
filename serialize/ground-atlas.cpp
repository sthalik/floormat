#include "ground-atlas.hpp"
#include "corrade-string.hpp"
#include "magnum-vector.hpp"
#include "pass-mode.hpp"
#include "compat/exception.hpp"
#include "compat/borrowed-ptr.hpp"
#include "src/ground-atlas.hpp"
#include "src/ground-def.hpp"
#include "loader/loader.hpp"
#include "loader/ground-cell.hpp"
#include "compat/slab-allocator.inl"
#include <tuple>
#include <mg/ImageData.h>
#include <mg/ImageView.h>
#include <nlohmann/json.hpp>

namespace nlohmann {

using namespace floormat;

void adl_serializer<ground_def>::to_json(floormat::nlohmann_json& j, const ground_def& x)
{
    using nlohmann::to_json;
    j = std::tuple<StringView, Vector2ub, pass_mode>{x.name, x.size, x.pass};
}

void adl_serializer<ground_def>::from_json(const floormat::nlohmann_json& j, ground_def& val)
{
    using nlohmann::from_json;
    val = {};
    val.name = j.at("name");
    val.size = j.at("size");
    if (j.contains("pass-mode"))
        val.pass = j["pass-mode"];
}

void adl_serializer<ground_cell>::to_json(floormat::nlohmann_json& j, const ground_cell& x)
{
    j = std::tuple<StringView, Vector2ub, pass_mode>{x.name, x.size, x.pass};
}

void adl_serializer<ground_cell>::from_json(const floormat::nlohmann_json& j, ground_cell& val)
{
    using nlohmann::from_json;
    val = {};
    val.name = j.at("name");
    fm_soft_assert(loader.check_atlas_name(val.name));
    val.size = j.at("size");
    if (j.contains("pass-mode"))
        val.pass = j["pass-mode"];
}


void adl_serializer<bptr<ground_atlas>>::to_json(floormat::nlohmann_json& j, const bptr<const ground_atlas>& x)
{
    j = std::tuple<StringView, Vector2ub, pass_mode>{x->name(), x->num_tiles2(), x->pass_mode()};
}

void adl_serializer<bptr<ground_atlas>>::from_json(const floormat::nlohmann_json& j, bptr<ground_atlas>& val)
{
    ground_def def = j;
    val = bptr<ground_atlas>(InPlace, move(def), loader.texture(loader.GROUND_TILESET_PATH, def.name));
}

} // namespace nlohmann
