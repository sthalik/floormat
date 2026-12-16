#include "anim-atlas.hpp"
#include "object.hpp"
#include "shaders/shader.hpp"
#include "compat/assert.hpp"
#include "compat/array-size.hpp"
#include "compat/enumerate.hpp"
#include "compat/exception.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/nanosecond.hpp"
#include "loader/loader.hpp"
#include <cmath>
#include <cr/BitArrayView.h>
#include <cr/StridedArrayView.h>
#include <mg/Color.h>
#include <mg/TextureFormat.h>
#include <mg/ImageView.h>
#include <mg/PixelFormat.h>

namespace floormat {

namespace {
constexpr inline char name_array[][3] = { "n", "ne", "e", "se", "s", "sw", "w", "nw", };
constexpr inline auto rot_count = unsigned(rotation_COUNT);
} // namespace

template class basic_bptr<anim_atlas, non_atomic_refcount>;
template class basic_bptr<const anim_atlas, non_atomic_refcount>;

static_assert(array_size(name_array) == rot_count);
static_assert(rot_count == 8);

u8 anim_atlas::rotation_to_index(StringView name)
{
    for (const auto& [i, rot_name] : enumerate(name_array))
        if (name == StringView{rot_name})
            return (u8)i;
    fm_throw("can't parse rotation name '{}'", name);
}

decltype(anim_atlas::_group_indices) anim_atlas::make_group_indices(const anim_def& a) noexcept
{
    std::array<u8, rot_count> array = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    };
    for (const auto& [i, g] : enumerate(a.groups))
        array[rotation_to_index(g.name)] = u8(i);
    return array;
}

anim_atlas::anim_atlas() noexcept : _frame_duration{object::frame_duration(0).stamp} {}
anim_atlas::anim_atlas(String name, const ImageView2D& image, anim_def info, bool placeholder) :
    _name{move(name)}, _bitmask{make_bitmask(image)},
    _info{move(info)}, _group_indices{make_group_indices(_info)},
    _frame_duration{object::frame_duration(_info.fps).stamp},
    _placeholder{placeholder}
{
    fm_soft_assert(!_info.groups.isEmpty());

    const Size<3> size = image.pixels().size();
    fm_soft_assert(size[0]*size[1] == _info.pixel_size.product());
    fm_soft_assert(image.format() == PixelFormat::RGB8Unorm || image.format() == PixelFormat::RGBA8Unorm);

    for (const auto pixel_size = _info.pixel_size;
         const auto& group : _info.groups)
        for (const auto& fr : group.frames)
        {
            fm_soft_assert(fr.size.product() != 0);
            fm_soft_assert(fr.offset < pixel_size);
            // Subtraction form avoids the wrap that offset+size can hide. Safe
            // because the assert above already established offset < pixel_size.
            fm_soft_assert(fr.size <= pixel_size - fr.offset);
        }
}

anim_atlas::~anim_atlas() noexcept = default;
anim_atlas::anim_atlas(anim_atlas&&) noexcept = default;
anim_atlas& anim_atlas::operator=(anim_atlas&&) noexcept = default;

StringView anim_atlas::name() const noexcept { return _name; }
bool anim_atlas::is_placeholder() const noexcept { return _placeholder || _name == loader_::INVALID; }
const anim_def& anim_atlas::info() const noexcept { return _info; }
Ns anim_atlas::frame_duration() const noexcept { return Ns{_frame_duration}; }

auto anim_atlas::group(rotation r) const -> const anim_group&
{
    const auto group_idx = _group_indices[usize(r)];
    fm_soft_assert(group_idx != 0xff);
    return _info.groups[group_idx];
}

auto anim_atlas::frame(rotation r, usize frame) const -> const anim_frame&
{
    const anim_group& g = group(r);
    fm_soft_assert(frame < g.frames.size());
    return g.frames[frame];
}

auto anim_atlas::frame_quad(const Vector3& center, rotation r, usize i) const noexcept -> quad
{
    const auto f = frame(r, i);
    const auto gx = (float)f.ground.x()*.5f, gy = (float)f.ground.y()*.5f;
    const auto size = Vector2(f.size);
    const auto sx = size.x()*.5f, sy = size.y()*.5f;
    const auto bottom_right = tile_shader::unproject({ sx - gx, sy - gy }),
               top_right    = tile_shader::unproject({ sx - gx,    - gy }),
               bottom_left  = tile_shader::unproject({    - gx, sy - gy }),
               top_left     = tile_shader::unproject({    - gx,    - gy });
    auto c = center + Vector3(group(r).offset);
    // Texcoords run texel center to texel center, so texels map 1:1 only from a quad on a whole pixel.
    // A half-pixel y (odd x+y) is rounded up, as point_to_pixelʹ() does for the clickable rect.
    const auto py = (c.x() + c.y())*.5f - c.z();
    c.z() += py - std::floor(py);
    return {{
        { c.x() + bottom_right.x(), c.y() + bottom_right.y(),  c.z() },
        { c.x() + top_right.x(),    c.y() + top_right.y(),     c.z() },
        { c.x() + bottom_left.x(),  c.y() + bottom_left.y(),   c.z() },
        { c.x() + top_left.x(),     c.y() + top_left.y(),      c.z() },
    }};
}

BitArray anim_atlas::make_bitmask(const ImageView2D& tex)
{
    if (tex.pixelSize() == 3)
        return {};

    // pixels() is 3-dimensional: {height, width, pixel bytes}.
    const auto size = tex.pixels().size();
    // make_bitmask_() memsets size()/8 bytes, so the count has to be a whole number of them.
    const auto nbits = (size[0]*size[1] + 7) & ~7uz;
    auto array = BitArray{NoInit, nbits};
    make_bitmask_(tex, array);
    return array;
}

BitArrayView anim_atlas::bitmask() const
{
    return _bitmask;
}

rotation anim_atlas::next_rotation_from(rotation r) const noexcept
{
    for (auto i = unsigned(r)+1; i < rot_count; i++)
        if (_group_indices[i] != 0xff)
            return rotation(i);
    for (const auto& [i, idx] : enumerate(_group_indices))
        if (idx != 0xff)
            return rotation(i);
    fm_abort("where did the rotations go?!");
}

rotation anim_atlas::prev_rotation_from(rotation r) const noexcept
{
    constexpr auto count = isize(rotation_COUNT);
    if (r < rotation_COUNT)
        for (auto i = isize(r)-1; i >= 0; i--)
            if (_group_indices[usize(i)] != 0xff)
                return rotation(i);
    for (auto i = count-1; i >= 0; i--)
        if (_group_indices[usize(i)] != 0xff)
            return rotation(i);
    fm_abort("where did the rotations go?!");
}

bool anim_atlas::check_rotation(rotation r) const noexcept
{
    return r < rotation_COUNT && _group_indices[usize(r)] < 0xff;
}

rotation anim_atlas::first_rotation() const noexcept
{
    for (const auto& [i, idx] : enumerate(_group_indices))
        if (idx == 0)
            return rotation(i);
    fm_abort("unreachable! can't find first rotation");
}

} // namespace floormat
