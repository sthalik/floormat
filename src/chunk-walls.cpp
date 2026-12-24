#include "chunk.hpp"
#include "tile-bbox.hpp"
#include "quads.hpp"
#include "scratch-sprite-list.hpp"
#include "wall-atlas.hpp"
#include "spritebatch.hpp"
#include "point.inl"
#include "depth.hpp"
#include "hole-cut.hpp"
#include "sprite-atlas.hpp"
#include "compat/function-view.hpp"
#include "compat/scratch-buffer.inl"
#include "shaders/shader.hpp"
#include "loader/loader.hpp"
#include <cr/Optional.h>
#include <cr/StructuredBindings.h>
#include <mg/Range.h>
#include <mg/BatchFunctions.h>

namespace floormat {

void chunk::ensure_alloc_walls()
{
    if (!_walls) [[unlikely]]
        _walls = Pointer<wall_stuff>{InPlaceInit};
}

void chunk::set_wall_north(u32 idx, const wall_image_proto& img)
{
    fm_debug_assert(idx < TILE_COUNT);
    ensure_alloc_walls();
    _walls->atlases[idx*2+0] = img.atlas;
    _walls->variants[idx*2+0] = img.variant;
    mark_walls_modified();
}

void chunk::set_wall_west(u32 idx, const wall_image_proto& img)
{
    fm_debug_assert(idx < TILE_COUNT);
    ensure_alloc_walls();
    _walls->atlases[idx*2+1] = img.atlas;
    _walls->variants[idx*2+1] = img.variant;
    mark_walls_modified();
}

void chunk::set_wall_north(local_coords pos, const wall_image_proto& img) { set_wall_north(pos.to_index(), img); }
void chunk::set_wall_west(local_coords pos, const wall_image_proto& img) { set_wall_west(pos.to_index(), img); }

namespace {

using Wall::Group_;
using Wall::Direction_;

struct HoleData
{
    Range2D pos;
    Math::Range1D<u8> z;
};

enum class HoleRegion : u8 { Wall, Corner };

ArrayView<HoleData> find_wall_holes_in_world_coords(ScratchBuffer<HoleData>& output, chunk& c,
                                                    local_coords tile_pos, bool IsWest, HoleRegion region)
{
    auto wall_bb = [&] -> Optional<Pair<Vector2, Vector2>> {
        auto tile = c[tile_pos];
        const auto* atlas = !IsWest ? tile.wall_north_atlas() : tile.wall_west_atlas();
        if (!atlas)
            return NullOpt;
        const auto d = (float)atlas->info().depth;
        const auto k = tile_pos.to_index();
        switch (region)
        {
        case HoleRegion::Wall:
            return !IsWest ? wall_north(k, d) : wall_west(k, d);
        case HoleRegion::Corner:
            return wall_corner(k, d);
        }
        return NullOpt;
    }();

    output.clear();

    if (wall_bb)
    {
        c.get_all_holes_in_bbox([&](Math::Range2D<float> bb, Math::Range1D<u8> z) {
            output.push_back({ bb, z });
        }, c, wall_bb->first(), wall_bb->second(), can_see_through_mask);
    }

    return output;
}

struct WallFragment
{
    Vector2 remove_from_start_xz, remove_from_end_xz;
    Range2D face_coords;
    Range3D world_coords;
};

struct WallCuttingBuffers
{
    ScratchBuffer<HoleData> hole_data;
    ScratchBuffer<Range2D> wall_fragments, next_wall_fragments;
    ScratchBuffer<WallFragment> fragdata, corner_fragdata;
};

ArrayView<WallFragment> cut_wall_face(ScratchBuffer<WallFragment>& output, WallCuttingBuffers& buffers,
                                      ArrayView<const HoleData> holes,
                                      local_coords tile_pos, float depth, bool IsWest, HoleRegion region)
{
    auto& wall_fragments = buffers.wall_fragments;
    auto& next_wall_fragments = buffers.next_wall_fragments;
    wall_fragments.clear();

    const unsigned XAxis = !IsWest ? 0 : 1;

    auto offset = TILE_SIZE2 * Vector2(tile_pos);
    auto off_x = offset[XAxis];
    auto [bb_along_min, bb_along_max] = [&] -> Pair<float, float> {
        switch (region)
        {
        case HoleRegion::Wall:   return { -half_tile<float>,         half_tile<float>  };
        case HoleRegion::Corner: return { -half_tile<float> - depth, -half_tile<float> };
        }
        return {};
    }();
    auto bb_min = Vector2{bb_along_min + off_x, 0},
         bb_max = Vector2{bb_along_max + off_x, tile_size_z};
    wall_fragments.push_back({bb_min, bb_max});


    for (auto hole : holes)
    {
        hole.z.max() = Math::min(hole.z.max(), u8{tile_size_z});
        hole.z.min() = Math::min({hole.z.min(), u8{tile_size_z}, hole.z.max()});

        fm_debug2_assert(hole.pos.min().x() <= hole.pos.max().x());
        fm_debug2_assert(hole.pos.min().y() <= hole.pos.max().y());
        fm_debug2_assert(hole.z.min() <= hole.z.max());

        const auto hole_slice = Range2D{
            {hole.pos.min()[XAxis], (float)hole.z.min()},
            {hole.pos.max()[XAxis], (float)hole.z.max()},
        };

        next_wall_fragments.clear();

        for (auto x : wall_fragments)
        {
            fm_debug2_assert(x.min().x() <= x.max().x());
            fm_debug2_assert(x.min().y() <= x.max().y());
            const auto frags = CutResult<float>::cut(x, hole_slice);

            for (auto i = 0u; i < frags.size; i++)
            {
                const auto& f = frags.array[i];
                fm_debug2_assert(f.min().x() <= f.max().x());
                fm_debug2_assert(f.min().y() <= f.max().y());
                fm_debug2_assert(Range2D{bb_min, bb_max}.contains(f));
                next_wall_fragments.push_back(f);
            }
#if 0
            if (frags.s != (u8)-1)
                for (auto i = 0u; i < frags.size; i++)
                    DBG << "good frag" << i << frags.array[i].min() << frags.array[i].max();
#endif
        }

        wall_fragments.swap(next_wall_fragments);
    }

#if 0
    DBG << "frags" << wall_fragments.size();
#endif

    output.clear();
    output.reserve(wall_fragments.size());

    for (auto w : wall_fragments)
    {
        Vector3 w_min{NoInit}, w_max{NoInit};
        w_min[XAxis] = w.min().x();
        w_max[XAxis] = w.max().x();
        w_min[1-XAxis] = -half_tile<float>;
        w_max[1-XAxis] = -half_tile<float>;
        w_min[2] = w.min().y();
        w_max[2] = w.max().y();

        auto frag = WallFragment {
            .remove_from_start_xz = w.min() - bb_min,
            .remove_from_end_xz = bb_max - w.max(),
            .face_coords = { w.min(), w.max() },
            .world_coords = { w_min, w_max },
        };
        fm_debug2_assert(frag.remove_from_start_xz.x() >= 0 && frag.remove_from_end_xz.x() >= 0);
        fm_debug2_assert(frag.remove_from_start_xz.y() >= 0 && frag.remove_from_end_xz.y() >= 0);
        fm_debug2_assert(frag.remove_from_start_xz.x() + frag.remove_from_end_xz.x() <= bb_max.x() - bb_min.x());
        fm_debug2_assert(frag.remove_from_start_xz.y() + frag.remove_from_end_xz.y() <= bb_max.y() - bb_min.y());
        output.push_back(frag);
    }

    return output;
}

template<Group_ G, bool IsWest>
constexpr i32 depth_offset_for_group(u32 depth)
{
    (void)depth;
    static_assert(G < Group_::COUNT);
    i32 part_offset = 0;
    switch (G)
    {
    case Group_::top:
    case Group_::side:
        part_offset = -1;
        break;
    default:
        break;
    }
    auto ret = part_offset;
    return ret;
}

u32 variant_index(u32 frame_count, global_coords coord, variant_t variant, bool is_west)
{
    if (variant == (variant_t)-1)
    {
        const auto t = Vector2i(coord);
        variant = (variant_t)(u32(t.x() + t.y()) + u32{is_west});
    }
    return variant % frame_count;
}

template<Group_ G, bool IsWest>
void do_wall_part(wall_atlas& A, chunk& c, chunk::wall_stuff& W,
                  ScratchSpriteList& wsl, WallCuttingBuffers& buffers,
                  global_coords coord, u32 tile, ArrayView<const WallFragment> fragments)
{
    constexpr auto D = IsWest ? Direction_::W : Direction_::N;
    const auto& dir = A.calc_direction(D);
    static_assert(Wall::Direction::groups[(usize)G].tag == G);
    constexpr auto member = Wall::Direction::groups[(usize)G].member;
    const auto& group = dir.*member;
    if (!group.is_defined)
        return;

    const u32 k = tile*2 + IsWest;
    const auto variant_2 = W.variants[k];
    const auto pos = local_coords{tile};
    const auto center = Vector3(point{c.coord(), pos, {}});
    const auto Depth = A.info().depth;
    const auto Depthʹ = (float)(int)Depth;
    const point tile_center {c.coord(), pos, {}};
    constexpr auto half = half_tile<Vector2i>;
    constexpr float X = (float)half.x(), Y = (float)half.y(), Z = TILE_SIZE.z();
    // All parts of the wall sample the lightmap just outside the middle of its face's foot.
    constexpr auto d = Quads::lightmap_sample_point_distance_from_face;
    const auto lightmap_sample_point = center.xy() + (!IsWest ? Vector2{0, -Y + d} : Vector2{-X + d, 0});

    if constexpr(G == Group_::side)
    {
        bool corner_ok = false, pillar_ok = false;

        if constexpr(!IsWest)
        {
            if (auto t = c.at_offset(pos, {-1, 0}); !(t && t->wall_north_atlas()))
            {
                if (W.atlases[k + 1]) // west on same tile
                    pillar_ok = true;
                if (auto t = c.at_offset(pos, {0, -1}); t && t->wall_west_atlas())
                    corner_ok = true;
            }
        }
        else
        {
            if (auto t = c.at_offset(pos, {0, -1}); !(t && t->wall_west_atlas()))
                if (auto t = c.at_offset(pos, {-1, 0}); t && t->wall_north_atlas())
                    corner_ok = true;
        }

        if (pillar_ok) [[unlikely]]
        {
            if (dir.top.is_defined)
            {
                const auto frames = A.frames(dir.top);
                const auto sprites = A.sprites(dir.top);
                const auto v2 = variant_index((u32)frames.size(), coord, variant_2, IsWest);
                const auto& frame = frames[v2];
                const auto& sp = sprites[v2];
                fm_assert(frame.size.x() == Depth);
                fm_assert(frame.size.y() >= Depth);
                const auto texcoords = loader.atlas().texcoords_for(
                    sp,
                    Vector2ui{0, frame.size.y() - Depth},
                    Vector2ui{Depth, Depth},
                    dir.top.mirrored);
                const auto depth_offset = depth_offset_for_group<Group_::top, IsWest>(A.depth());
                const Quads::depths depth = {
                    Depth::value_at(tile_center + Vector2i{-half.x() - (int)Depth, -half.y() - (int)Depth}, depth_offset),
                    Depth::value_at(tile_center + Vector2i{-half.x(), -half.y() - (int)Depth}, depth_offset),
                    Depth::value_at(tile_center + Vector2i{-half.x() - (int)Depth, -half.y()}, depth_offset),
                    Depth::value_at(tile_center + Vector2i{-half.x(), -half.y()}, depth_offset),
                };
                for (const auto& frag : fragments)
                {
                    if (frag.remove_from_start_xz.x() != 0.f)
                        continue;
                    const float frag_top_z = Z - frag.remove_from_end_xz.y();
                    const Quads::quad quad = {{
                        {-X - Depthʹ, -Y - Depthʹ, frag_top_z},
                        {-X,          -Y - Depthʹ, frag_top_z},
                        {-X - Depthʹ, -Y,          frag_top_z},
                        {-X,          -Y,          frag_top_z},
                    }};
                    Quads::vertexes v;
                    for (u8 j = 0; j < 4; j++)
                    {
                        const auto k = Quads::ccw_order[j];
                        v[j] = {quad[k] + center, texcoords[k], depth[k], {}};
                    }
                    Quads::set_lightmap_sample_point(v, lightmap_sample_point);
                    wsl.add(v, depth[0]);
                }
            }
        }
        if (corner_ok) [[unlikely]]
        {
            const auto corner_holes = find_wall_holes_in_world_coords(buffers.hole_data, c, pos, IsWest, HoleRegion::Corner);
            const auto corner_frags = cut_wall_face(buffers.corner_fragdata, buffers, corner_holes, pos, Depthʹ,
                                                    IsWest, HoleRegion::Corner);

            const auto depth_offset = depth_offset_for_group<Group_::corner, IsWest>(A.depth());

            if (dir.corner.is_defined)
            {
                const auto frames = A.frames(dir.corner);
                const auto sprites = A.sprites(dir.corner);
                const auto v2 = variant_index((u32)frames.size(), coord, variant_2, IsWest);
                const auto& frame = frames[v2];
                const auto& sp = sprites[v2];
                for (const auto& frag : corner_frags)
                {
                    const auto& rs = frag.remove_from_start_xz;
                    const auto& re = frag.remove_from_end_xz;
                    fm_debug2_assert(frame.size.y() == tile_size_z);
                    fm_debug2_assert((unsigned)rs.x() + (unsigned)re.x() <= frame.size.x());
                    fm_debug2_assert((unsigned)rs.y() + (unsigned)re.y() <= frame.size.y());
                    const auto sub_size = Vector2ui{
                        frame.size.x() - (unsigned)rs.x() - (unsigned)re.x(),
                        frame.size.y() - (unsigned)rs.y() - (unsigned)re.y(),
                    };
                    if (!sub_size.x() || !sub_size.y())
                        continue;
                    // same face-start/texture-side flip rule as the wall group
                    const bool tex_flip = IsWest != dir.corner.mirrored;
                    const auto sub_offset_loc = Vector2ui{!tex_flip ? (unsigned)rs.x() : (unsigned)re.x(), (unsigned)re.y()};
                    const auto texcoords = loader.atlas().texcoords_for(
                        sp, sub_offset_loc, sub_size, dir.corner.mirrored);
                    const auto frag_zmin = rs.y();
                    const auto frag_zmax = Z - re.y();
                    Quads::quad quad;
                    Quads::depths depth;
                    if constexpr (!IsWest)
                    {
                        quad = {{
                            {-X          - re.x(), -Y, frag_zmin},
                            {-X          - re.x(), -Y, frag_zmax},
                            {-X - Depthʹ + rs.x(), -Y, frag_zmin},
                            {-X - Depthʹ + rs.x(), -Y, frag_zmax},
                        }};
                        depth = Quads::depth_quad<0, 0, 1, 1>(
                            tile_center + Vector2i{-half.x() - (int)re.x(), -half.y()},
                            tile_center + Vector2i{-half.x() - (int)Depth + (int)rs.x(), -half.y()},
                            depth_offset);
                    }
                    else
                    {
                        quad = {{
                            {-X, -Y - Depthʹ + rs.x(), frag_zmin},
                            {-X, -Y - Depthʹ + rs.x(), frag_zmax},
                            {-X, -Y          - re.x(), frag_zmin},
                            {-X, -Y          - re.x(), frag_zmax},
                        }};
                        depth = Quads::depth_quad(
                            tile_center + Vector2i{-half.x(), -half.y() - (int)re.x()},
                            tile_center + Vector2i{-half.x(), -half.y() - (int)Depth + (int)rs.x()},
                            depth_offset);
                    }
                    auto v = Quads::make_vertexes(quad, texcoords, depth, center);
                    Quads::set_lightmap_sample_point(v, lightmap_sample_point);
                    wsl.add(v, depth[0]);
                }
            }
        }
    }

    {
        const auto frames = A.frames(group);
        const auto sprites = A.sprites(group);
        const auto v2 = variant_index((u32)frames.size(), coord, variant_2, IsWest);
        const auto& frame = frames[v2];
        const auto& sp = sprites[v2];
        const auto depth_offset = depth_offset_for_group<G, IsWest>(A.depth());

        for (const auto& frag : fragments)
        {
            const auto& rs = frag.remove_from_start_xz;
            const auto& re = frag.remove_from_end_xz;

            fm_debug2_assert(rs.x() >= 0 && re.x() >= 0 && rs.y() >= 0 && re.y() >= 0);
            fm_debug2_assert(rs.x() + re.x() <= (float)tile_size_xy);
            fm_debug2_assert(rs.y() + re.y() <= (float)tile_size_z);

            // face-start maps to texture-left for north, texture-right for west,
            // and group.mirrored flips the texture again, swapping the sides back.
            const bool tex_flip = IsWest != group.mirrored;
            const auto tex_left  = !tex_flip ? (unsigned)rs.x() : (unsigned)re.x();
            const auto tex_right = !tex_flip ? (unsigned)re.x() : (unsigned)rs.x();

            if constexpr (G == Group_::wall)
            {
                // wall texture: {tile_size_xy, tile_size_z}
                // pixel x = primary axis, pixel y = z (low pixel y = high z)
                fm_debug2_assert(frame.size == Vector2ui{tile_size_xy, tile_size_z});
                fm_debug2_assert(tex_left + tex_right <= frame.size.x());
                fm_debug2_assert((unsigned)rs.y() + (unsigned)re.y() <= frame.size.y());
                const auto sub_offset_loc = Vector2ui(tex_left, (unsigned)re.y());
                const auto sub_size = frame.size - Vector2ui(tex_left + tex_right, (unsigned)rs.y() + (unsigned)re.y());
                if (!sub_size.x() || !sub_size.y())
                    continue;
                const auto texcoords = loader.atlas().texcoords_for(sp, sub_offset_loc, sub_size, group.mirrored);

                Quads::quad quad;
                if constexpr (!IsWest)
                    quad = {{
                        { X - re.x(), -Y, rs.y()},
                        { X - re.x(), -Y, Z - re.y()},
                        {-X + rs.x(), -Y, rs.y()},
                        {-X + rs.x(), -Y, Z - re.y()},
                    }};
                else
                    quad = {{
                        {-X, -Y + rs.x(), rs.y()},
                        {-X, -Y + rs.x(), Z - re.y()},
                        {-X,  Y - re.x(), rs.y()},
                        {-X,  Y - re.x(), Z - re.y()},
                    }};

                Quads::depths depth;
                if constexpr (!IsWest)
                    depth = Quads::depth_quad(tile_center + Vector2i{-half.x() + (int)rs.x(), -half.y()},
                                              tile_center + Vector2i{half.x() - (int)re.x(), -half.y()},
                                              depth_offset);
                else
                    depth = Quads::depth_quad(tile_center + Vector2i{-half.x(), half.y() - (int)re.x()},
                                              tile_center + Vector2i{-half.x(), -half.y() + (int)rs.x()},
                                              depth_offset);

                auto v = Quads::make_vertexes(quad, texcoords, depth, center);
                Quads::set_lightmap_sample_point(v, lightmap_sample_point);
                wsl.add(v, depth[0]);
            }
            else if constexpr (G == Group_::side)
            {
                fm_debug2_assert(frame.size.y() == tile_size_z);
                fm_debug2_assert((unsigned)rs.y() + (unsigned)re.y() <= frame.size.y());
                const auto sub_offset_loc = Vector2ui(0, (unsigned)re.y());
                const auto sub_size = Vector2ui(frame.size.x(), frame.size.y() - (unsigned)rs.y() - (unsigned)re.y());
                if (!sub_size.y())
                    continue;
                const auto texcoords = loader.atlas().texcoords_for(sp, sub_offset_loc, sub_size, group.mirrored);

                const auto frag_x1 =  X - re.x();
                const auto frag_y1 =  Y - re.x();

                Quads::quad quad;
                if constexpr (!IsWest)
                    quad = {{
                        {frag_x1, -Y - Depthʹ, rs.y()},
                        {frag_x1, -Y - Depthʹ, Z - re.y()},
                        {frag_x1, -Y,          rs.y()},
                        {frag_x1, -Y,          Z - re.y()},
                    }};
                else
                    quad = {{
                        {-X,          frag_y1, rs.y()},
                        {-X,          frag_y1, Z - re.y()},
                        {-X - Depthʹ, frag_y1, rs.y()},
                        {-X - Depthʹ, frag_y1, Z - re.y()},
                    }};

                Quads::depths depth;
                if constexpr (!IsWest)
                    depth = Quads::depth_quad<0,0,1,1>(tile_center + Vector2i{half.x() - (int)re.x(), -half.y() - (int)Depth},
                                                       tile_center + Vector2i{half.x() - (int)re.x(), -half.y()},
                                                       depth_offset);
                else
                    depth = Quads::depth_quad<0,0,1,1>(tile_center + Vector2i{-half.x(), half.y() - (int)re.x()},
                                                       tile_center + Vector2i{-half.x() - (int)Depth, half.y() - (int)re.x()},
                                                       depth_offset);

                auto v = Quads::make_vertexes(quad, texcoords, depth, center);
                Quads::set_lightmap_sample_point(v, lightmap_sample_point);
                wsl.add(v, depth[0]);
            }
            else if constexpr (G == Group_::top)
            {
                fm_debug2_assert(frame.size == Vector2ui{Depth, tile_size_xy});
                fm_debug2_assert((unsigned)rs.x() + (unsigned)re.x() <= frame.size.y());
                // the top texture's y axis runs along the wall for both directions,
                // and mirror flips only its x axis, so the y trims never swap.
                const auto sub_offset_loc = Vector2ui(0, (unsigned)re.x());
                const auto sub_size = Vector2ui(frame.size.x(), frame.size.y() - (unsigned)rs.x() - (unsigned)re.x());
                if (!sub_size.y())
                    continue;
                const auto texcoords = loader.atlas().texcoords_for(sp, sub_offset_loc, sub_size, group.mirrored);

                const auto frag_z = Z - re.y();
                Quads::quad quad;
                if constexpr (!IsWest)
                    quad = {{
                        {-X + rs.x(), -Y - Depthʹ, frag_z},
                        { X - re.x(), -Y - Depthʹ, frag_z},
                        {-X + rs.x(), -Y,          frag_z},
                        { X - re.x(), -Y,          frag_z},
                    }};
                else
                    quad = {{
                        {-X,          -Y + rs.x(), frag_z},
                        {-X,           Y - re.x(), frag_z},
                        {-X - Depthʹ, -Y + rs.x(), frag_z},
                        {-X - Depthʹ,  Y - re.x(), frag_z},
                    }};

                Quads::depths depth;
                if constexpr (!IsWest)
                    depth = {
                        Depth::value_at(tile_center + Vector2i{-half.x() + (int)rs.x(), -half.y() - (int)Depth}, depth_offset),
                        Depth::value_at(tile_center + Vector2i{half.x() - (int)re.x(), -half.y() - (int)Depth}, depth_offset),
                        Depth::value_at(tile_center + Vector2i{-half.x() + (int)rs.x(), -half.y()}, depth_offset),
                        Depth::value_at(tile_center + Vector2i{half.x() - (int)re.x(), -half.y()}, depth_offset),
                    };
                else
                    depth = {
                        Depth::value_at(tile_center + Vector2i{-half.x(), -half.y() + (int)rs.x()}, depth_offset),
                        Depth::value_at(tile_center + Vector2i{-half.x(), half.y() - (int)re.x()}, depth_offset),
                        Depth::value_at(tile_center + Vector2i{-half.x() - (int)Depth, -half.y() + (int)rs.x()}, depth_offset),
                        Depth::value_at(tile_center + Vector2i{-half.x() - (int)Depth, half.y() - (int)re.x()}, depth_offset),
                    };

                Quads::vertexes v;
                for (u8 j = 0; j < 4; j++)
                {
                    const auto k = Quads::ccw_order[j];
                    v[j] = {quad[k] + center, texcoords[k], depth[k], {}};
                }
                Quads::set_lightmap_sample_point(v, lightmap_sample_point);
                wsl.add(v, depth[0]);
            }
            else
                static_assert(false);
        }
    }
}

template<bool IsWest>
void do_wall_tile(chunk& c, chunk::wall_stuff& W, ScratchSpriteList& wsl, WallCuttingBuffers& buffers,
                  global_coords coord, u32 k)
{
    auto* Aʹ = W.atlases[k*2 + IsWest].get();
    if (!Aʹ)
        return;
    auto& A = *Aʹ;
    const auto pos = local_coords{k};
    const auto holes = find_wall_holes_in_world_coords(buffers.hole_data, c, pos, IsWest, HoleRegion::Wall);
    const auto fragments = cut_wall_face(buffers.fragdata, buffers, holes, pos, (float)(int)A.info().depth,
                                         IsWest, HoleRegion::Wall);
    do_wall_part<Group_::wall, IsWest>(A, c, W, wsl, buffers, coord, k, fragments);
    do_wall_part<Group_::side, IsWest>(A, c, W, wsl, buffers, coord, k, fragments);
    do_wall_part<Group_::top,  IsWest>(A, c, W, wsl, buffers, coord, k, fragments);
}

} // namespace

void chunk::ensure_wall_mesh(SpriteBatch& sb)
{
    if (!_walls)
        return;
    if (_walls_modified)
    {
        _walls_modified = false;
        auto& W = *_walls;
        WallCuttingBuffers buffers;
        ScratchSpriteList mesh;
        for (u32 k = TILE_COUNT; k--; ) // front-to-back, so early-Z rejects more fragments
        {
            const auto coord = global_coords{_coord, local_coords{k}};

            static_assert(Wall::Group_COUNT == /* 5 */ 4);
            static_assert((int)Direction_::COUNT == 2);

            do_wall_tile<false>(*this, W, mesh, buffers, coord, k);
            do_wall_tile<true>(*this, W, mesh, buffers, coord, k);
        }
        wall_static_mesh.assign(mesh);
    }
    sb.emit(wall_static_mesh);
}

} // namespace floormat
