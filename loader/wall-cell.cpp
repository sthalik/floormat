#include "wall-cell.hpp"
#include "loader.hpp"
#include "serialize/lisp-plist.hpp"
#include "src/wall-atlas.hpp"
#include "compat/borrowed-ptr.hpp"

namespace floormat {

template<maybe_const<wall_cell> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("name"_s, x.name);
}

Array<wall_cell> wall_cell::load_atlas_list()
{
    char buf[fm_FILENAME_MAX];
    auto path = loader.make_atlas_path(buf, loader.WALL_TILESET_PATH, "walls.sexp"_s);
    return lisp_helper::from_lisp<Array<wall_cell>>(path);
}

} // namespace floormat
