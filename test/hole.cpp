#include "app.hpp"
#include "run.hpp"
#include "compat/any-of.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/function-view.hpp"
#include "compat/constantly.hpp"
#include "compat/nanosecond.inl"
#include "src/tile-image.hpp"
#include "src/hole.hpp"
#include "src/hole-cut.hpp"
#include "src/pass-through.hpp"
#include "src/spritebatch.hpp"
#include "src/world.hpp"
#include "loader/loader.hpp"

namespace floormat {
namespace {

struct bbox
{
    Vector2i position;
    Vector2ub bbox_size;

    constexpr operator Math::Range2D<Int>() const
    {
        auto min = position - Vector2i{bbox_size/2};
        return { min, min + Vector2i{bbox_size} };
    }
};

auto cut(bbox rect, bbox hole, Vector2i offset)
{
    auto rectʹ = bbox { rect.position + offset, rect.bbox_size };
    auto holeʹ = bbox { hole.position + offset, hole.bbox_size };
    return CutResult<Int>::cut(rectʹ, holeʹ).size;
}

void test1(Vector2i offset)
{
    constexpr auto rect = bbox{{}, {50, 50}};
#if 1
    fm_assert_not_equal(0, cut(rect, {{ 49,   0}, {50, 50}}, offset));
    fm_assert_not_equal(0, cut(rect, {{  0,  49}, {50, 50}}, offset));
    fm_assert_not_equal(0, cut(rect, {{ 49,  49}, {50, 50}}, offset));
#endif
#if 1
    fm_assert_not_equal(0, cut(rect, {{-49,   0}, {50, 50}}, offset));
    fm_assert_not_equal(0, cut(rect, {{  0, -49}, {50, 50}}, offset));
    fm_assert_not_equal(0, cut(rect, {{ 49, -49}, {50, 50}}, offset));
#endif
#if 1
    fm_assert_equal(0, cut(rect, {{ 0,  0}, {50, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{ 0,  0}, {49, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{ 1,  0}, {50, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{50,  0}, {50, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{ 0, 50}, {50, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{50, 50}, {50, 50}}, offset));
#endif
#if 1
    fm_assert_equal(0, cut(rect, {{ 9,  9}, {70, 70}}, offset));
    fm_assert_equal(2, cut(rect, {{11, 11}, {70, 70}}, offset));
    fm_assert_equal(1, cut(rect, {{10, 11}, {70, 70}}, offset));
    fm_assert_equal(0, cut(rect, {{10, 10}, {70, 70}}, offset));
    fm_assert_equal(2, cut(rect, {{20, 20}, {70, 70}}, offset));
#endif
#if 1
    fm_assert_equal(1, cut(rect, {{ 1,  0}, {50, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{ 0,  1}, {50, 50}}, offset));
    fm_assert_equal(2, cut(rect, {{ 1,  1}, {50, 50}}, offset));
    fm_assert_equal(2, cut(rect, {{49, 49}, {50, 50}}, offset));
    fm_assert_equal(1, cut(rect, {{50, 50}, {50, 50}}, offset));
#endif
#if 1
    // todo! coverage
#endif
}

auto make_search_predicate(const CutResult<int>& res)
{
    return [&](Vector2i min, Vector2i max) -> bool {
        return any_of(ArrayView<const Range2Di>{res.array.data(), res.size},
                      [&](const Range2Di& r) { return r.min() == min && r.max() == max; });
    };
}

void test2()
{
    const auto res = CutResult<int>::cut(bbox{{}, Vector2ub{tile_size_xy}}, bbox{-half_tile<Vector2i>, Vector2ub{tile_size_xy}});
    fm_assert(res.size == 2);
    const auto has = make_search_predicate(res);
    fm_assert(has({-32, 0}, {32, 32}));
    fm_assert(has({0, -32}, {32, 0}));
}

void test3()
{
    constexpr auto h = half_tile<int>;

    {
        const auto res = CutResult<Int>::cut({-h, -1}, {h, 1}, {-2, -100}, {2, 100});
        fm_assert(res.found());
        fm_assert_equal(2, (int)res.size);
    }
    {
        const auto res = CutResult<Int>::cut({-h, 0}, {h, 0}, {-2, -100}, {2, 100});
        fm_assert(res.found());
        fm_assert_equal(2, (int)res.size);
        const auto has = make_search_predicate(res);
        fm_assert(has({-h, 0}, {-2, 0}));
        fm_assert(has({ 2, 0}, { h, 0}));
    }
}

void test_degenerate()
{
    constexpr auto h = half_tile<float>;

    struct WallPos {
        Vector2 left, right;
    };

    constexpr auto w = WallPos {
        { -h, -h },
        {  h, -h },
    };

    {
        // degenerate case with no area
        const auto res = CutResult<float>::cut(w.left, w.right, w.left - Vector2{0, 1}, {});
        fm_assert(res.found());
        fm_assert_equal(1, res.size);
        const auto x = res.array[0];
        constexpr auto expected = Range2D { { 0, -h}, {h, -h} };
        fm_assert_equal(expected.min(), x.min());
        fm_assert_equal(expected.max(), x.max());
    }
    {
        // now hole has no area
        const auto res = CutResult<float>::cut(w.left, w.right, {-h, -h}, {h, -h});
        fm_assert(!res.found());
        fm_assert_equal(1, res.size);
        fm_assert_equal(w.left, res.array[0].min());
        fm_assert_equal(w.right, res.array[0].max());
    }
}

void test_neighbor_dirty()
{
    auto w = world();
    constexpr chunk_coords_ C{0, 0, 0}, N{1, 0, 0};

    auto& c = w[C];
    auto& n = w[N];

    n.ensure_passability();
    fm_assert(!n.is_passability_modified());
    // _pass_modified starts out set, which is what used to swallow the neighbor marking
    fm_assert(c.is_passability_modified());

    const auto pass_gen = n.pass_gen();
    const auto gen0 = n.pass_gen_without_marking_grids();
    auto h = w.make_object<hole>(w.make_id(), global_coords{C, {15, 8}}, hole_proto{});
    fm_assert(n.is_passability_modified());
    fm_assert_not_equal(gen0, n.pass_gen_without_marking_grids());

    n.ensure_passability();
    fm_assert(!n.is_passability_modified());
    fm_assert(c.is_passability_modified());

    const auto gen1 = n.pass_gen_without_marking_grids();
    c.remove_object(*h, h->index());
    fm_assert(n.is_passability_modified());
    fm_assert_not_equal(gen1, n.pass_gen_without_marking_grids());
    fm_assert_equal(pass_gen, n.pass_gen());
}

// Bit i is set when world::neighbor_offsets[i] satisfies pred.
template<typename F> u32 neighbor_bits(F&& pred)
{
    u32 ret = 0;
    for (auto i = 0u; i < world::neighbor_offsets.size(); i++)
        if (pred(Vector2i(world::neighbor_offsets[i])))
            ret |= 1u << i;
    return ret;
}

// Bit i is set when the neighbor of C at world::neighbor_offsets[i] returns true from is_marked.
u32 marked_neighbor_bits(world& w, chunk_coords_ C,
                         bool (chunk::*is_marked)() const noexcept = &chunk::is_passability_modified)
{
    const auto neighbors = w.neighbors(C);
    u32 ret = 0;
    for (auto i = 0u; i < neighbors.size(); i++)
        if ((neighbors[i]->*is_marked)())
            ret |= 1u << i;
    return ret;
}

void test_neighbors_marked_by_hole_rect()
{
    auto w = world();
    constexpr chunk_coords_ C{0, 0, 0};
    for (i16 j = -1; j <= 1; j++)
        for (i16 i = -1; i <= 1; i++)
            (void)w[chunk_coords_{i, j, 0}];
    const auto marked_after = [&](auto&& change) {
        w[C].ensure_passability();
        for (auto* n : w.neighbors(C))
            n->ensure_passability();
        change();
        fm_assert(w[C].is_passability_modified());
        return marked_neighbor_bits(w, C);
    };
    const auto east = neighbor_bits([](Vector2i off) { return off == Vector2i{1, 0}; });
    const auto north_west = neighbor_bits([](Vector2i off) { return off.x() <= 0 && off.y() <= 0; });

    // A neighbor's colliders end less than 0x100 px past it, so a 64 px hole on C's middle tile reaches none.
    bptr<hole> h;
    fm_assert_equal(0u, marked_after([&] {
        h = w.make_object<hole>(w.make_id(), global_coords{C, {8, 8}}, hole_proto{});
    }));
    fm_assert_equal(0u, marked_after([&] { h->set_enabled(false); }));

    const auto teleport = [&](local_coords pos) {
        auto i = h->index();
        h->teleport_to(i, global_coords{C, pos}, {}, rotation_COUNT);
    };
    fm_assert_equal(east, marked_after([&] { teleport({15, 8}); }));
    fm_assert_equal(east, marked_after([&] { teleport({8, 8}); }));
    fm_assert_equal(east, marked_after([&] { h->set_bbox({}, {127, 0}, {255, 64}, h->pass); }));
    fm_assert_equal(east, marked_after([&] { h->set_bbox({}, {}, Vector2ub(tile_size_xy), h->pass); }));
    fm_assert_equal(north_west, marked_after([&] { teleport({0, 0}); }));
    fm_assert_equal(north_west, marked_after([&] { w[C].remove_object(*h, h->index()); }));
}

void test_height_change_marks_only_wall_meshes()
{
    auto w = world();
    constexpr chunk_coords_ C{0, 0, 0};
    for (i16 j = -1; j <= 1; j++)
        for (i16 i = -1; i <= 1; i++)
            w[chunk_coords_{i, j, 0}].ensure_alloc_walls();
    const auto h = w.make_object<hole>(w.make_id(), global_coords{C, {15, 8}}, hole_proto{});
    const auto east = neighbor_bits([](Vector2i off) { return off == Vector2i{1, 0}; });
    SpriteBatch sb;

    const auto raise_by_30 = +[](hole& x) {
        auto i = x.index();
        x.teleport_to(i, point::normalize_coords(x.position(), Vector3i{0, 0, 30}), x.r);
    };
    for (auto change : { +[](hole& x) { x.set_height(10); }, raise_by_30 })
    {
        for (i16 j = -1; j <= 1; j++)
            for (i16 i = -1; i <= 1; i++)
                w[chunk_coords_{i, j, 0}].ensure_passability();
        for (i16 j = -1; j <= 1; j++)
            for (i16 i = -1; i <= 1; i++)
                w[chunk_coords_{i, j, 0}].ensure_wall_mesh(sb);
        const auto pass_gen = w.max_pass_gen(C, 1);
        change(*h);
        fm_assert(w[C].are_walls_modified());
        fm_assert_equal(east, marked_neighbor_bits(w, C, &chunk::are_walls_modified));
        fm_assert(!w[C].is_passability_modified());
        fm_assert_equal(0u, marked_neighbor_bits(w, C));
        fm_assert_equal(pass_gen, w.max_pass_gen(C, 1));
    }
}

void test_cut_starts_at_z_offset()
{
    auto w = world();
    constexpr chunk_coords_ C{0, 0, 0};
    auto& c = w[C];
    hole_proto p;
    p.height = 53;
    p.z_offset = 101;
    const auto h = w.make_object<hole>(w.make_id(), global_coords{C, {8, 8}}, p);

    const auto cut = [&] {
        const auto ctr = Vector2{8, 8} * tile_size<Vector2>;
        u32 count = 0;
        Math::Range1D<u8> ret;
        chunk::get_all_holes_in_bbox([&](Math::Range2D<float>, Math::Range1D<u8> z) { count++; ret = z; },
                                     c, ctr - Vector2{1}, ctr + Vector2{1}, can_see_through_mask);
        fm_assert_equal(1u, count);
        return ret;
    };
    const auto set_z_offset = [&](u8 z_offset) {
        auto i = h->index();
        h->teleport_to(i, point{C, {8, 8}, {}, z_offset}, h->r);
    };

    fm_assert(cut() == (Math::Range1D<u8>{101, 154}));
    set_z_offset(157);
    fm_assert(cut() == (Math::Range1D<u8>{157, tile_size_z}));
    set_z_offset(tile_size_z - 1);
    fm_assert(cut() == (Math::Range1D<u8>{tile_size_z - 1, tile_size_z}));
}

} // namespace
} // namespace floormat

namespace floormat::Run {
namespace {

void test_walking1(StringView instance_name, Function make_dt, double accel, u32 max_steps)
{
    const auto W = wall_image_proto{ loader.wall_atlas("empty"), 0 };

    {
        auto w = world();
        w[{0,0,0}].set_wall_west({8,8}, W);

        bool ret1 = run(w, make_dt,
                       Start{
                           .name = "test_walking1"_s,
                           .instance = instance_name,
                           .pt = {{0,0,0}, {0,8}, {}},
                           .accel = accel,
                           .rotation = E,
                       },
                       Expected{
                           .pt = {{0,0,0}, {7, 8}, {8,0}}, // distance_L1 == 3
                           .time = 7600.15*Millisecond,
                       },
                       Grace{
                           .time = 300*Millisecond,
                           .distance_L1 = 4,
                           .max_steps = max_steps,
                       });
        fm_assert(ret1);
    }
    {
        auto w = world();
        w[{0,0,0}].set_wall_west({ 8,8}, W);
        w[{0,0,0}].set_wall_west({12,8}, W);

        const auto p = hole_proto{};
        auto h = w.make_object<hole>(w.make_id(), global_coords{{0, 0, 0}, {8, 8}}, p);
        h->set_bbox({}, {}, {128, 48}, pass_mode::pass);

        bool ret2 = run(w, make_dt,
                       Start{
                           .name = "test_walking1_2"_s,
                           .instance = instance_name,
                           .pt = {{0,0,0}, {0,8}, {}},
                           .accel = accel,
                           .rotation = E,
                       },
                       Expected{
                           .pt = {{0,0,0}, {11, 8}, {8,0}}, // distance_L1 == 3
                           .time = 11.9*Seconds,
                       },
                       Grace{
                           .time = 300*Millisecond,
                           .distance_L1 = 4,
                           .max_steps = max_steps,
                       });
        fm_assert(ret2);
    }
}

} // namespace
} // namespace floormat::Run

namespace floormat {

void Test::test_hole()
{
    constexpr Vector2i offsets[] = {
        {  0,     0},
        { 110,  105},
        {  15,  110},
        {- 15, -110},
        {-110,  -15},
    };

    for (auto offset : offsets)
        test1(offset);

    test2();
    test3();
    test_degenerate();
    test_neighbor_dirty();
    test_neighbors_marked_by_hole_rect();
    test_height_change_marks_only_wall_meshes();
    test_cut_starts_at_z_offset();

    using namespace Run;

    test_walking1("dt=16.667 accel=1",   constantly(Millisecond * 16.667),    1, Grace::default_max_steps);
    test_walking1("dt=16.667 accel=2",   constantly(Millisecond * 16.667),    2, Grace::default_max_steps);
    test_walking1("dt=16.667 accel=5",   constantly(Millisecond * 16.667),    5, Grace::default_max_steps);
    test_walking1("dt=16.667 accel=0.5", constantly(Millisecond * 16.667),  0.5, Grace::default_max_steps*2);
    test_walking1("dt=33.334 accel=1",   constantly(Millisecond * 33.334),    1, Grace::default_max_steps);
    test_walking1("dt=33.334 accel=2",   constantly(Millisecond * 33.334),    2, Grace::default_max_steps);
    test_walking1("dt=33.334 accel=5",   constantly(Millisecond * 33.334),    5, Grace::default_max_steps);
    test_walking1("dt=33.334 accel=10",  constantly(Millisecond * 33.334),   10, Grace::default_max_steps);
    test_walking1("dt=50.000 accel=1",   constantly(Millisecond * 50.000),    1, Grace::default_max_steps);
    test_walking1("dt=50.000 accel=2",   constantly(Millisecond * 50.000),    2, Grace::default_max_steps);
    test_walking1("dt=50.000 accel=5",   constantly(Millisecond * 50.000),    5, Grace::default_max_steps);
    test_walking1("dt=100.00 accel=1",   constantly(Millisecond * 100.00),    1, Grace::default_max_steps);
    test_walking1("dt=100.00 accel=2",   constantly(Millisecond * 100.00),    2, Grace::default_max_steps);
    test_walking1("dt=100.00 accel=0.5", constantly(Millisecond * 100.00),  0.5, Grace::default_max_steps);
    test_walking1("dt=200.00 accel=1",   constantly(Millisecond * 200.00),    1, Grace::default_max_steps);
    test_walking1("dt=1.0000 accel=1",   constantly(Millisecond * 1.0000),    1, Grace::very_slow_max_steps);
    test_walking1("dt=1.0000 accel=0.5", constantly(Millisecond * 1.0000),  0.5, Grace::very_slow_max_steps);
}

} // namespace floormat
