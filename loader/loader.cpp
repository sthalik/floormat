#include "impl.hpp"
#include "compat/debug.hpp"

namespace floormat {

using detail::loader::loader_impl;

loader_& loader = [] -> loader_&
{
    static loader_impl loader_singleton{};
    return loader_singleton;
}();

loader_::loader_() = default;
loader_::~loader_() noexcept = default;

StringView loader_::strip_prefix(StringView name)
{
    if (name.hasPrefix(ANIM_PATH))
        return name.exceptPrefix(ANIM_PATH.size());
    if (name.hasPrefix(SCENERY_PATH))
        return name.exceptPrefix(SCENERY_PATH.size());
    if (name.hasPrefix(VOBJ_PATH))
        return name.exceptPrefix(VOBJ_PATH.size());
    if (name.hasPrefix(GROUND_TILESET_PATH))
        return name.exceptPrefix(GROUND_TILESET_PATH.size());
    if (name.hasPrefix(WALL_TILESET_PATH))
        return name.exceptPrefix(WALL_TILESET_PATH.size());
    if (name == INVALID)
        return name;
    Fatal{} << "loader_::strip_prefix: filename" << quoted(name) << "doesn't have a recognized directory prefix";
}

bool loader_::maybe_init_system()
{
    return detail::loader::system_init(static_cast<loader_impl&>(loader));
}

const StringView loader_::ANIM_PATH = "art/anim/"_s;
const StringView loader_::SCENERY_PATH = "art/scenery/"_s;
const StringView loader_::TEMP_PATH = "../../../"_s;
const StringView loader_::VOBJ_PATH = "art/vobj/"_s;
const StringView loader_::GROUND_TILESET_PATH = "art/ground/"_s;
const StringView loader_::WALL_TILESET_PATH = "art/walls/"_s;

} // namespace floormat
