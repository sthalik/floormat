#pragma once
#include "tile-image.hpp"
#include "compat/borrowed-ptr.h"

namespace floormat {

class chunk;
class anim_atlas;

struct tile_proto final
{
    bptr<class ground_atlas> ground_atlas;
    bptr<class wall_atlas> wall_north_atlas, wall_west_atlas;
    variant_t ground_variant = 0, wall_north_variant = 0, wall_west_variant = 0;

    tile_image_proto ground() const noexcept;
    wall_image_proto wall_north() const noexcept;
    wall_image_proto wall_west() const noexcept;

    friend bool operator==(const tile_proto& a, const tile_proto& b) noexcept;
};

struct tile_ref final
{
    tile_ref(const class chunk& c, u8 i) noexcept;

    tile_image_ref ground() const noexcept;
    wall_image_ref wall_north() const noexcept;
    wall_image_ref wall_west() const noexcept;

    const class ground_atlas* ground_atlas() const noexcept;
    const class wall_atlas* wall_north_atlas() const noexcept;
    const class wall_atlas* wall_west_atlas() const noexcept;

    explicit operator tile_proto() const noexcept;

    const class chunk& chunk() const noexcept;
    usize index() const noexcept;

    friend bool operator==(const tile_ref& a, const tile_ref& b) noexcept;

private:
    const class chunk* _chunk;
    u8 i;
};

} //namespace floormat
