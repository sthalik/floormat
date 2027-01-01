#include "impl.hpp"
#include "vobj-cell.hpp"
#include "compat/exception.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/path.hpp"
#include "src/anim-atlas.hpp"
#include "src/anim.hpp"
#include "serialize/lisp-plist.hpp"
#include <cr/GrowableArray.h>
#include <cr/StridedArrayView.h>
#include <mg/ImageData.h>
#include <mg/ImageView.h>

namespace floormat::detail::loader {
struct vobj {
    String name, descr, image_filename;
};

template<maybe_const<struct vobj> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("name"_s, x.name);
    f.optional_field("description"_s, x.descr);
    f.required_field("image"_s, x.image_filename);
}

::floormat::bptr<class anim_atlas> loader_impl::make_vobj_anim_atlas(StringView name, StringView image_filename)
{
    auto tex = texture(VOBJ_PATH, image_filename);
    anim_def def;
    def.object_name = name;
    const auto size = tex.pixels().size();
    const auto width = (unsigned)size[1], height = (unsigned)size[0];
    def.pixel_size = { width, height };
    def.nframes = 1;
    def.fps = 0;
    {
        auto group = anim_group {
            .name = "n"_s,
            .frames = { InPlaceInit, {
                anim_frame {
                    .ground = Vector2i(def.pixel_size/2),
                    .size = def.pixel_size,
                }},
            },
        };
        def.groups = Array<anim_group>{ValueInit, 1};
        def.groups[0] = move(group);
    }

    const auto format = tex.format();
    const auto px_size = (usize)tex.pixels().size()[2];  // 3 for RGB, 4 for RGBA
    const auto row_stride = (usize)width * px_size;
    const auto* src_base = (const char*)tex.pixels().data();
    PixelStorage storage;
    storage.setRowLength((Int)width);
    storage.setAlignment(1);
    const ImageView2D view{storage, format,
                           {(Int)width, (Int)height},
                           ArrayView<const void>{src_base, (usize)height * row_stride}};
    auto sp = atlas().add(view);
    def.groups[0].sprites = Array<const SpriteAtlas::Sprite*>{ValueInit, 1};
    def.groups[0].sprites[0] = sp.raw();

    return ::floormat::bptr<class anim_atlas>(InPlace, name, tex, move(def));
}

void loader_impl::get_vobj_list()
{
    fm_assert(vobjs.isEmpty());

    arrayClear(vobjs);
    vobj_atlas_map.clear();
    const auto vec = lisp_helper::from_lisp<Array<struct vobj>>(Path::join(VOBJ_PATH, "vobj.sexp"_s));

    arrayReserve(vobjs, vec.size());
    vobj_atlas_map.set_load_factor(vec.size());

    for (const auto& [name, descr, img_name] : vec)
    {
        auto atlas = make_vobj_anim_atlas(name, img_name);
        auto info = vobj_cell{name, descr ? descr : name, atlas};
        arrayAppend(vobjs, move(info));
        const auto& x = vobjs.back();
        vobj_atlas_map[x.atlas->name()] = vobjs.size() - 1;
    }

    fm_assert(!vobjs.isEmpty());
}

ArrayView<const vobj_cell> loader_impl::vobj_list()
{
    if (vobjs.isEmpty())
        get_vobj_list();
    fm_assert(!vobjs.isEmpty());
    return vobjs;
}

const struct vobj_cell& loader_impl::vobj(StringView name)
{
    if (vobjs.isEmpty())
        get_vobj_list();
    const usize* it = vobj_atlas_map.find(name);
    if (!it)
        fm_throw("no such vobj '{}'", name);
    return vobjs[*it];
}

} // namespace floormat::detail::loader
