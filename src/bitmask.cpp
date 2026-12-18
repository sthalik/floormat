#include "compat/exception.hpp"
#include "compat/assert.hpp"
#include "anim-atlas.hpp"
#include <bit>
#include <cstring>
#include <cr/BitArray.h>
#include <cr/StridedArrayView.h>
#include <mg/ImageView.h>

#ifdef __clang__
#pragma GCC diagnostic ignored "-Wused-but-marked-unused"
#endif
#undef HWY_DISABLED_TARGETS
#define HWY_DISABLED_TARGETS (HWY_AVX2 - 1)
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "src/bitmask.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

// foreach_target.h includes this file again for each target, and HWY_ONCE is true only in the last inclusion.
#ifndef FLOORMAT_BITMASK_CPP_SHARED
#define FLOORMAT_BITMASK_CPP_SHARED
namespace floormat {

using u8 = u8;
using u32 = u32;

namespace {

constexpr u8 amin = 32;

} // namespace

} // namespace floormat
#endif

HWY_BEFORE_NAMESPACE();
namespace floormat::HWY_NAMESPACE {
namespace {

template<bool IsDivisibleBy8>
[[fm_always_inline]]
void bm_rowsʹ(const u8* __restrict src, u8* __restrict dest, u32 W, u32 H, u32 S)
{
    namespace hn = hwy::HWY_NAMESPACE;
    // A block's N bits, shifted left by up to 7, fit in acc.
    constexpr hn::CappedTag<u8, 32> d8;
    constexpr hn::Repartition<i8, decltype(d8)> di8;
    constexpr hn::Repartition<i16, decltype(d8)> di16;
    constexpr hn::Repartition<i32, decltype(d8)> di32;
    const auto N = (u32)hn::Lanes(d8);

    // Bit 7 of clamp(alpha + 128 - amin, 0, 255) holds alpha >= amin.
    constexpr auto alpha_bias = (u8)(amin <= 128 ? 128 - amin : amin - 128);
    const auto bias = hn::Dup128VecFromValues(d8, 0, 0, 0, alpha_bias,
                                                0, 0, 0, alpha_bias,
                                                0, 0, 0, alpha_bias,
                                                0, 0, 0, alpha_bias);
    const auto apply_bias = [&](auto px) {
        if constexpr (amin <= 128)
            return hn::SaturatedAdd(px, bias);
        else
            return hn::SaturatedSub(px, bias);
    };
    // Alpha occupies the high byte on SVE and little-endian targets.
    constexpr auto alpha_high = [](auto v) {
        if constexpr (std::endian::native == std::endian::big && !HWY_TARGET_IS_SVE)
            return hn::ShiftLeft<24>(v);
        else
            return v;
    };

    for (u32 j = 0; j < H; j++)
    {
        const auto* row = src + (usize)j * S;
        const auto bitʹ = (H - j - 1)*W;
        auto* p = dest + (bitʹ >> 3);
        u64 acc = 0;
        u32 have = bitʹ & 7, i = 0;

        if constexpr(IsDivisibleBy8)
            for (; i + N <= W; i += N)
            {
                const auto* q = row + (usize)i*4;
                const auto v0 = alpha_high(hn::BitCast(di32, apply_bias(hn::LoadU(d8, q + 0*N))));
                const auto v1 = alpha_high(hn::BitCast(di32, apply_bias(hn::LoadU(d8, q + 1*N))));
                const auto v2 = alpha_high(hn::BitCast(di32, apply_bias(hn::LoadU(d8, q + 2*N))));
                const auto v3 = alpha_high(hn::BitCast(di32, apply_bias(hn::LoadU(d8, q + 3*N))));
                // Signed saturation keeps each lane's sign through both demotions.
                const auto v = hn::OrderedDemote2To(di8, hn::OrderedDemote2To(di16, v0, v1),
                                                         hn::OrderedDemote2To(di16, v2, v3));
#if HWY_MAX_BYTES <= 64
                const u64 mask_bits = hn::BitsFromMask(di8, hn::Lt(v, hn::Zero(di8)));
#else
                // Scalable targets have no BitsFromMask. StoreMaskBits writes lanes 8k..8k+7 into byte k.
                u64 mask_bits = 0;
                hn::StoreMaskBits(di8, hn::Lt(v, hn::Zero(di8)), (u8*)&mask_bits);
                if constexpr (std::endian::native == std::endian::big)
                    mask_bits = std::byteswap(mask_bits);
#endif
                acc |= mask_bits << have;
                // have is in [0,7] before every block, so each block fills exactly N/8 bytes.
                u64 w = 0;
                std::memcpy(&w, p, N/8);
                // Byte k in memory takes bits 8k..8k+7 of acc.
                if constexpr (std::endian::native == std::endian::big)
                    w |= std::byteswap(acc);
                else
                    w |= acc;
                std::memcpy(p, &w, N/8);
                p += N/8;
                acc >>= N;
            }
        for (; i < W; i++)
        {
            acc |= (u64)(row[(usize)i*4 + 3] >= amin) << have;
            if (++have >= 8)
            {
                *p++ |= (u8)acc;
                acc >>= 8;
                have -= 8;
            }
        }
        if (have)
            *p |= (u8)acc;
    }
}

void bm_rows(const u8* src, u8* dest, u32 W, u32 H, u32 S)
{
    namespace hn = hwy::HWY_NAMESPACE;
    constexpr hn::CappedTag<u8, 32> d8;
    const auto N = (u32)hn::Lanes(d8);

    if (N % 8 == 0)
        bm_rowsʹ<true>(src, dest, W, H, S);
    else
        bm_rowsʹ<false>(src, dest, W, H, S);
}

} // namespace
} // namespace floormat::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace floormat {

HWY_EXPORT(bm_rows);

#if 1
void anim_atlas::make_bitmask_(const ImageView2D& tex, BitArray& bitmask)
{
    const auto pixels = tex.pixels();
    fm_soft_assert(tex.pixelSize() == 4);
    fm_assert(bitmask.offset() == 0);

    const auto* src   = (const u8*)pixels.data();
    auto* const dest  = (u8*)bitmask.data();
    const auto stride = (u32)pixels.stride()[0];
    const auto size   = pixels.size();
    const auto width  = (u32)size[1];
    const auto height = (u32)size[0];

    fm_debug_assert(bitmask.size() % 8 == 0);
    std::memset(bitmask.data(), 0, bitmask.size()/8);

    HWY_DYNAMIC_DISPATCH(bm_rows)(src, dest, width, height, stride);
}
#else
void anim_atlas::make_bitmask_(const ImageView2D& tex, BitArray& bitmask)
{
    const auto pixels = tex.pixels();
    fm_soft_assert(tex.pixelSize() == 4);
    bitmask.resetAll();

    const auto* const src = (const unsigned char*)pixels.data();
    const auto stride = (usize)pixels.stride()[0];
    const auto size   = pixels.size();
    const auto width  = size[1], height = size[0];

    for (auto j = 0u; j < height; j++)
        for (auto i = 0u; i < width; i++)
            bitmask.set((height - j - 1)*width + i, src[(j*stride + i*4)+3] >= amin);
}
#endif

} // namespace floormat
#endif
