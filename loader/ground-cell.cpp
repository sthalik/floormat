#include "ground-cell.hpp"
#include "loader.hpp"
#include "serialize/lisp-plist.hpp"
#include "serialize/pass-mode.hpp"
#include "src/ground-atlas.hpp"
#include "compat/borrowed-ptr.hpp"

namespace floormat {

template<maybe_const<ground_cell> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("name"_s, x.name);
    f.required_field("size"_s, x.size);
    f.optional_field("pass-mode"_s, x.pass);
}

Array<ground_cell> ground_cell::load_atlas_list()
{
    char buf[fm_FILENAME_MAX];
    auto path = loader.make_atlas_path(buf, loader.GROUND_TILESET_PATH, "ground.sexp"_s);
    return lisp_helper::from_lisp<Array<ground_cell>>(path);
}

} // namespace floormat
