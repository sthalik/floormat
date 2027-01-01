#include "ground-atlas.hpp"
#include "quads.hpp"
#include "tile-image.hpp"
#include "compat/assert.hpp"
#include "compat/exception.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/limits.hpp"
#include "loader/loader.hpp"
#include <cr/GrowableArray.h>
#include <cr/StridedArrayView.h>
#include <mg/ImageView.h>
#include <mg/PixelFormat.h>
#include <mg/PixelStorage.h>

namespace floormat {

template class basic_bptr<ground_atlas, non_atomic_refcount>;
template class basic_bptr<const ground_atlas, non_atomic_refcount>;

ground_atlas::ground_atlas(ground_def info, const ImageView2D& image) :
    _def{move(info)}, _path{make_path(_def.name)}
{
    //Debug{} << "make ground_atlas" << _def.name;
    constexpr auto variant_max = limits<variant_t>::max;
    fm_soft_assert(num_tiles() <= variant_max);
    fm_soft_assert(_def.size.x() > 0 && _def.size.y() > 0);

    const Vector2ui img_size{(u32)image.size().x(), (u32)image.size().y()};
    fm_soft_assert(img_size.product() > 0);
    fm_soft_assert(image.format() == PixelFormat::RGB8Unorm);
    fm_soft_assert(img_size % Vector2ui{_def.size} == Vector2ui());
    const Vector2ui tile_px = img_size / Vector2ui{_def.size};

    arrayReserve(_frame_sprites, num_tiles());
    for (usize i = 0; i < num_tiles(); i++)
    {
        const u32 gx = (u32)(i % _def.size.x());
        const u32 gy = (u32)(i / _def.size.x());
        const u32 td_x = gx * tile_px.x();
        const u32 td_y = gy * tile_px.y();
        // Y-flip: Magnum bottom-up, .sexp top-down. See loader/anim-traits.cpp.
        const u32 mem_y_start = img_size.y() - td_y - tile_px.y();
        PixelStorage sub_storage = image.storage();
        sub_storage.setRowLength((Int)img_size.x())
                   .setSkip({(Int)td_x, (Int)mem_y_start, 0});
        const ImageView2D view{sub_storage, image.format(),
                               {(Int)tile_px.x(), (Int)tile_px.y()}, image.data()};
        arrayAppend(_frame_sprites, loader.atlas().add(view));
    }
}

ground_atlas::ground_atlas(const ground_atlas& a, StringView name) :
    _def{a._def}, _path{make_path(name)}, _placeholder{true}
{
    _def.name = name;
    arrayAppend(_frame_sprites, a._frame_sprites);
}

Quads::texcoords ground_atlas::texcoords_for_id(usize i) const
{
    fm_assert(i < num_tiles());
    return loader.atlas().texcoords_for(_frame_sprites[i], false);
}

auto ground_atlas::raw_sprite_array() const -> ArrayView<const sprite> { return _frame_sprites; }

usize ground_atlas::num_tiles() const { return Vector2ui{_def.size}.product(); }
Vector2ub ground_atlas::num_tiles2() const { return _def.size; }
StringView ground_atlas::name() const { return _def.name; }
bool ground_atlas::is_placeholder() const noexcept { return _placeholder || _def.name == loader_::INVALID; }
enum pass_mode ground_atlas::pass_mode() const { return _def.pass; }

String ground_atlas::make_path(StringView name)
{
    char buf[fm_FILENAME_MAX];
    auto sv = loader.make_atlas_path(buf, loader.GROUND_TILESET_PATH, name);
    return String{sv};
}

} // namespace floormat
