#include "scenery-traits.hpp"
#include "atlas-loader-storage.hpp"
#include "scenery-cell.hpp"
#include "loader.hpp"
#include "anim-cell.hpp"
#include "compat/assert.hpp"
#include "compat/exception.hpp"
#include "src/tile-defs.hpp"
#include "src/anim-atlas.hpp"
#include "src/anim.hpp"
#include "compat/variant.hpp"
#include <cr/Optional.h>

namespace floormat::detail::loader {

using scenery_traits = atlas_loader_traits<scenery_proto>;
StringView scenery_traits::loader_name() { return "scenery_proto"_s; }
auto scenery_traits::atlas_of(const Cell& x) -> const Optional<Atlas>& { return x.proto; }
auto scenery_traits::atlas_of(Cell& x) -> Optional<Atlas>& { return x.proto; }
StringView scenery_traits::name_of(const Cell& x) { return x.name; }
String& scenery_traits::name_of(Cell& x) { return x.name; }

void scenery_traits::atlas_list(Storage& s)
{
    fm_debug_assert(s.name_map.empty());
    s.cell_array = scenery_cell::load_atlas_list();
    s.name_map[::floormat::loader.INVALID] = -1uz;
}

auto scenery_traits::make_invalid_atlas(Storage& s) -> Cell
{
    fm_debug_assert(!s.invalid_atlas);
    auto proto = scenery_proto{};
    proto.atlas = ::floormat::loader.invalid_anim_atlas().atlas;
    proto.bbox_size = Vector2ub{tile_size_xy/2};
    proto.subtype = generic_scenery_proto{false, true};
    return { .name = ::floormat::loader.INVALID, .atlas_name = {}, .proto_without_atlas = {}, .proto = proto, };
}

auto scenery_traits::make_atlas(StringView, const Cell& c) -> Optional<scenery_proto>
{
    scenery_proto p = c.proto_without_atlas;
    p.atlas = ::floormat::loader.anim_atlas(c.atlas_name, loader_::SCENERY_PATH);
    if (p.r == rotation_COUNT)
        p.r = p.atlas->first_rotation();
    if (p.scenery_type() == scenery_type::door)
    {
        const auto& info = p.atlas->info();
        fm_soft_assert(info.fps > 0 && info.nframes > 0);
        const auto& frames = p.atlas->group(p.r).frames;
        fm_soft_assert(!frames.isEmpty());
        p.frame = u16(frames.size()-1);
    }
    return p;
}

auto scenery_traits::make_cell(StringView) -> Optional<Cell>
{
    return {};
}

} // namespace floormat::detail::loader
