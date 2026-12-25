#include "raycast-dense-world.hpp"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/tile-image.hpp"
#include "src/wall-atlas.hpp"
#include "loader/loader.hpp"
#include "compat/borrowed-ptr.hpp"

namespace floormat {

world make_dense_world()
{
    constexpr auto var = (variant_t)-1;
    auto wall1_ = loader.wall_atlas("test1"_s);
    auto wall2_ = loader.wall_atlas("concrete1"_s);
    auto wall1  = wall_image_proto{wall1_, var};
    auto wall2  = wall_image_proto{wall2_, var};

    auto w = world{};

    constexpr i16 cmin = -10, cmax = 10;

    auto hash2 = [](u32 x, u32 y) -> u32 {
        u32 h = x * 0x9E3779B1u + y * 0x85EBCA77u;
        h ^= h >> 16; h *= 0xC2B2AE3Du;
        h ^= h >> 13; h *= 0x27D4EB2Du;
        h ^= h >> 16;
        return h;
    };

    for (i16 cx = cmin; cx <= cmax; cx++)
        for (i16 cy = cmin; cy <= cmax; cy++)
        {
            auto& ch = w[{cx, cy, 0}];
            for (u8 lx = 0; lx < 16; lx++)
                for (u8 ly = 0; ly < 16; ly++)
                {
                    u32 fx = (u32)(cx + 16) * 16 + lx;
                    u32 fy = (u32)(cy + 16) * 16 + ly;

                    if ((hash2(fx,           fy ^ 0xA5A5u) & 0x1Fu) == 0u)
                        ch.set_wall_north({lx, ly}, wall1);
                    if ((hash2(fx ^ 0x5A5Au, fy)           & 0x1Fu) == 0u)
                        ch.set_wall_west({lx, ly}, wall2);
                }
            ch.mark_modified();
        }

    return w;
}

} // namespace floormat
