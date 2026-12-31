#include "impl.hpp"
#include "compat/debug.hpp"

namespace floormat {

using detail::loader::loader_impl;

loader_& loader_::get_loader()
{
    static loader_impl loader_singleton{};
    return loader_singleton;
}

loader_& loader = loader_::get_loader();
loader_::loader_() = default;
loader_::~loader_() noexcept = default;

StringView loader_::strip_prefix(StringView name)
{
    for (auto prefix : { ANIM_PATH, SCENERY_PATH, VOBJ_PATH, GROUND_TILESET_PATH, WALL_TILESET_PATH })
        if (name.hasPrefix(prefix))
            return name.exceptPrefix(prefix.size());
    if (name == INVALID)
        return name;
    Fatal{} << "loader_::strip_prefix: filename" << quoted(name) << "doesn't have a recognized directory prefix";
}

bool loader_::maybe_init_system()
{
    auto& loader = static_cast<loader_impl&>(loader_::get_loader());
    return detail::loader::system_init(loader);
}

} // namespace floormat
