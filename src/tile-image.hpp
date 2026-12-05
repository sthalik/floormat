#pragma once
#include "tile-defs.hpp"
#include "compat/borrowed-ptr.h"

namespace floormat {

class ground_atlas;
class wall_atlas;

template<typename Atlas>
struct image_proto_
{
    bptr<Atlas> atlas;
    variant_t variant = 0;

    bool operator==(const image_proto_<Atlas>& b) const noexcept;
    explicit operator bool() const noexcept;
};

template<typename Atlas>
struct const_image_ref_ final
{
    const Atlas* atlas = nullptr;
    variant_t variant = 0;

    bool operator==(const const_image_ref_&) const noexcept = default;
    explicit operator bool() const noexcept { return atlas != nullptr; }
};

using tile_image_proto = image_proto_<ground_atlas>;
using wall_image_proto = image_proto_<wall_atlas>;
using const_tile_image_ref = const_image_ref_<ground_atlas>;
using const_wall_image_ref = const_image_ref_<wall_atlas>;

} // namespace floormat
