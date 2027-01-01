#include "scenery-cell.hpp"
#include "loader.hpp"
#include "serialize/lisp-plist.hpp"
#include "serialize/scenery.hpp"

namespace floormat {

Array<scenery_cell> scenery_cell::load_atlas_list()
{
    char buf[fm_FILENAME_MAX];
    auto path = loader.make_atlas_path(buf, loader.SCENERY_PATH, "scenery.sexp"_s);
    return lisp_helper::from_lisp<Array<scenery_cell>>(path);
}

} // namespace floormat
