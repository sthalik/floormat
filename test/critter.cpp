#include "app.hpp"
#include "run.hpp"
#include "compat/pairwise.hpp"
#include "src/point.inl"
#include "src/world.hpp"
#include "src/critter.hpp"
#include "src/critter-script.hpp"
#include "src/search-astar.hpp"
#include "src/search-result.hpp"
#include "src/anim-atlas.hpp"
#include "src/scenery-proto.hpp"
#include "src/tile-image.hpp"
#include "src/raycast-line.hpp"
#include "src/sweep-aabb.hpp"
#include "src/chunk.hpp"
#include "loader/scenery-cell.hpp"
#include "loader/loader.hpp"
#include "loader/anim-cell.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/function-view.hpp"
#include "compat/constantly.hpp"
#include "compat/nanosecond.inl"
#include "compat/variant.hpp"
#include <cr/GrowableArray.h>
#include <cstdio>

namespace floormat::Run {

namespace {

void test1(StringView instance_name, const Function& make_dt, double accel, u32 max_steps)
{
    const auto W = wall_image_proto{ loader.wall_atlas("empty"), 0 };

    auto w = world();
    w[{0,0,0}].set_wall_north({8,9}, W);
    w[{0,1,0}].set_wall_north({8,0}, W);

    bool ret = run(w, make_dt,
                   Start{
                       .name = "test1"_s,
                       .instance = instance_name,
                       .pt = {{0,0,0}, {8,15}, {-8,  8}},
                       .accel = accel,
                       .rotation = N,
                   },
                   Expected{
                       .pt = {{0,0,0}, {8, 9}, {-6,-15}}, // distance_L1 == 3
                       .time = 6950*Millisecond,
                   },
                   Grace{
                       .time = 300*Millisecond,
                       .distance_L1 = 4,
                       .max_steps = max_steps,
                   });
    fm_assert(ret);
}

void test2(StringView instance_name, const Function& make_dt, double accel, u32 max_steps)
{
    const auto W = wall_image_proto{ loader.wall_atlas("empty"), 0 };

    auto w = world();
    w[{-1,-1,0}].set_wall_north({13,13}, W);
    w[{-1,-1,0}].set_wall_west({13,13}, W);
    w[{1,1,0}].set_wall_north({4,5}, W);
    w[{1,1,0}].set_wall_west({5,4}, W);

    bool ret = run(w, make_dt,
               Start{
                   .name = "test2"_s,
                   .instance = instance_name,
                   .pt = {{-1,-1,0}, {13,14}, {-15,-29}},
                   .accel = accel,
                   .rotation = SE,
               },
               Expected{
                   .pt = {{1,1,0}, {4, 4}, {8,8}},
                   .time = 35'100*Millisecond,
               },
               Grace{
                   .time = 500*Millisecond,
                   .distance_L1 = 4,
                   .max_steps = max_steps,
               });
    fm_assert(ret);
}

void test3(StringView instance_name, const Function& make_dt, double accel, rotation r, bool no_unroll)
{
    const auto W = wall_image_proto{ loader.wall_atlas("empty"), 0 };
    auto S = loader.scenery("table0");

    auto w = world();
    w[{-1,-1,0}].set_wall_north({13,13}, W);
    w[{-1,-1,0}].set_wall_west({13,13}, W);
    w[{1,1,0}].set_wall_north({4,5}, W);
    w[{1,1,0}].set_wall_west({5,4}, W);
    w.make_scenery(w.make_id(), {{}, {0, 0}}, scenery_proto(S));
    w.make_scenery(w.make_id(), {{}, {1, 1}}, scenery_proto(S));
    w.make_scenery(w.make_id(), {{}, {14, 14}}, scenery_proto(S));
    w.make_scenery(w.make_id(), {{}, {15, 15}}, scenery_proto(S));
    w[{}].sort_objects();

    if (no_unroll)
    {
        // reproduce the bug from commit 2b5a6e3f
        object_id id = 0;
        auto npc = w.ensure_player_character(id, make_proto((float)accel));
        npc->set_bbox({}, {}, {4,4}, pass_mode::blocked);
    }

    bool ret = run(w, make_dt,
           Start{
               .name = "test3"_s,
               .instance = instance_name,
               .pt = {{0,0,0}, {8,8}, {}},
               .accel = accel,
               .rotation = r,
               .silent = true,
           },
           Expected{
               .pt = {},
               .time = Ns{},
           },
           Grace{
               //.time = 15*Second,
               //.distance_L1 = (u32)-1,
               .max_steps = 1000,
               .no_crash = true,
           });
    fm_assert(!ret); // tiemout 300s reached
}

constexpr auto walk_start = point{{0, 0, 0}, {8, 8}, {0, 0}};

point walk_for(rotation r, Ns dt_per_step, Ns total)
{
    auto w = world();
    object_id id = 0;
    auto npc_ = w.ensure_player_character(id, make_proto(1.f));
    auto& npc = *npc_;
    auto idx = npc.index();
    npc.teleport_to(idx, walk_start, rotation_COUNT);
    Ns elapsed{0};
    while (elapsed < total)
    {
        npc.update_movement(idx, dt_per_step, r);
        elapsed = elapsed + dt_per_step;
    }
    return npc.position();
}

void test_dt_invariance()
{
    constexpr Ns total = Second;
    // 60 frames: 60 cardinal steps, 60/√2 diagonal ones
    for (auto [r, expected] : { std::pair{rotation::N, Vector2i{0, -60}}, std::pair{rotation::SE, Vector2i{42, 42}} })
    {
        const auto p_1ms   = walk_for(r, Millisecond * 1.0,    total);
        const auto p_60fps = walk_for(r, Millisecond * 16.667, total);
        const auto p_30fps = walk_for(r, Millisecond * 33.334, total);
        const auto p_10fps = walk_for(r, Millisecond * 100.0,  total);

        constexpr u32 tol = 2;
        fm_assert_equal(expected, p_60fps - walk_start);
        fm_assert(point::distance_l1(p_1ms,   p_60fps) <= tol);
        fm_assert(point::distance_l1(p_30fps, p_60fps) <= tol);
        fm_assert(point::distance_l1(p_10fps, p_60fps) <= tol);
    }
}

void test_diag_leftover_to_cardinal()
{
    auto w = world();
    object_id id = 0;
    auto npc_ = w.ensure_player_character(id, make_proto(1.f));
    auto& npc = *npc_;
    auto idx = npc.index();
    const auto frame = Second / npc.atlas->info().fps;

    // 4 frames buy 2 diagonal steps of √2 frames and leave 1.17 frames
    const auto walk_diagonal = [&] {
        npc.teleport_to(idx, walk_start, rotation_COUNT);
        npc.delta = {};
        for (auto i = 0u; i < 4; i++)
            npc.update_movement(idx, frame, rotation::SE);
        fm_assert_equal(Vector2i{2, 2}, npc.position() - walk_start);
        return npc.position();
    };

    const auto p0 = walk_diagonal();
    npc.update_movement(idx, frame, rotation::E);
    fm_assert_equal(Vector2i{2, 0}, npc.position() - p0);

    const auto p1 = walk_diagonal();
    auto dt = frame;
    (void)npc.move_toward(idx, dt, point::normalize_coords(p1, Vector2i{10, 0}));
    fm_assert_equal(Vector2i{2, 0}, npc.position() - p1);
}

void test_unspent_dt_tiny_speed()
{
    auto w = world();
    object_id id = 0;
    auto& npc = *w.ensure_player_character(id, make_proto(1e-13f));
    auto idx = npc.index();
    npc.teleport_to(idx, walk_start, rotation_COUNT);
    npc.delta = object::ns_to_delta(Second / npc.atlas->info().fps);
    auto dt = Ns{};
    (void)npc.move_toward(idx, dt, walk_start);
    fm_assert(dt <= Ns{u64{1} << 53});
}

// Stored time is already speed-scaled, so without a check it would move a critter of speed 0.
void test_speed_zero_stays()
{
    auto w = world();
    object_id id = 0;
    auto& npc = *w.ensure_player_character(id, make_proto(1.f));
    auto idx = npc.index();
    const auto frame = Second / npc.atlas->info().fps;
    npc.teleport_to(idx, walk_start, rotation_COUNT);
    npc.delta = object::ns_to_delta(frame * 1.2);
    npc.speed = 0;
    npc.update_movement(idx, frame, rotation::E);
    fm_assert_equal(walk_start, npc.position());
    fm_assert(npc.delta == 0);
}

// test-8x8 has one frame and no fps, so fps 0. Its critter keeps the time but never takes a step or
// turns, since turning a static object moves its offset.
void test_fps_zero_stays()
{
    auto w = world();
    object_id id = 0;
    auto proto = make_proto(1.f);
    proto.atlas = loader.anim_atlas("test-8x8", loader.ANIM_PATH);
    auto& npc = *w.ensure_player_character(id, move(proto));
    fm_assert(npc.atlas->info().fps == 0);
    auto idx = npc.index();
    npc.teleport_to(idx, walk_start, rotation::N);
    const auto dest = point::normalize_coords(walk_start, Vector2i{100, 50});

    npc.update_movement(idx, Second, rotation::E);
    auto dt = Second;
    const auto res1 = npc.move_toward(idx, dt, dest);
    fm_assert(!res1.blocked && !res1.moved && dt == Ns{});
    dt = Second;
    const auto res2 = npc.move_toward(idx, dt, walk_start, dest);
    fm_assert(!res2.blocked && !res2.moved && dt == Ns{});

    fm_assert_equal(walk_start, npc.position());
    fm_assert(npc.r == rotation::N);
    fm_assert(npc.delta == object::ns_to_delta(Second * 3u));

    // 2^53 ns, the most alloc_ticks() takes, still pays for no step. A step cost whose
    // frame_duration(0) * length product wrapped around 64 bits would be under 2^48 ns.
    dt = Ns{u64{1} << 53};
    const auto res3 = npc.move_toward(idx, dt, dest);
    dt = Ns{u64{1} << 53};
    const auto res4 = npc.move_toward(idx, dt, walk_start, dest);
    fm_assert(!res3.blocked && !res3.moved && !res4.blocked && !res4.moved);
    fm_assert_equal(walk_start, npc.position());
}

void test_missing_atlas_walks()
{
    auto w = world();
    object_id id = 0;
    auto proto = make_proto(1.f);
    proto.atlas = loader.make_placeholder_anim_atlas(loader.INVALID, {.fps = 30});
    auto& npc = *w.ensure_player_character(id, move(proto));
    auto idx = npc.index();
    npc.teleport_to(idx, walk_start, rotation::N);
    npc.update_movement(idx, Second, rotation::E);
    fm_assert_equal(Vector2i{30, 0}, npc.position() - walk_start);
    fm_assert(npc.r == rotation::E);
}

// A diagonal step at fps 1 costs 1.41 s, so delta has to hold more than a second.
void test_delta_range()
{
    const auto t = Second * 1.5;
    fm_assert(object::ns_to_delta(t) == t.stamp);
    fm_assert(object::ns_to_delta(Second * 5u) == u32(-1));
    fm_assert(object::fraction_to_ns(u32(-1)) == Second);
}

void test_alloc_ticks_clamp()
{
    const auto frame = object::frame_duration(60);
    const auto max = frame * 4096u - Ns{1u};
    fm_assert_equal(max, object::alloc_ticks(frame * 4096u, 0, frame, 1.f));
    fm_assert_equal(max, object::alloc_ticks(max, 0, frame, 1.f));
    fm_assert_equal(Ns{1u}, object::frame_duration(u32(-1)));
    fm_assert_equal(Ns{u64{1} << 53}, object::alloc_ticks(Millisecond * 100u, 0, object::frame_duration(0), 1e9f));
}

// 100 ms at speed 1e6 is 1e14 ns, far over 4096 frames, so the ticks of every call are cut.
void test_speed_huge()
{
    auto w = world();
    object_id id = 0;
    auto& npc = *w.ensure_player_character(id, make_proto(1e6f));
    auto idx = npc.index();
    npc.teleport_to(idx, walk_start, rotation_COUNT);
    const auto dest = point::normalize_coords(walk_start, Vector2i{100, 50});

    npc.update_movement(idx, Millisecond * 100u, rotation::E);

    npc.teleport_to(idx, walk_start, rotation_COUNT);
    auto dt = Millisecond * 100u;
    (void)npc.move_toward(idx, dt, dest);

    npc.teleport_to(idx, walk_start, rotation_COUNT);
    dt = Millisecond * 100u;
    (void)npc.move_toward(idx, dt, walk_start, dest);
}

struct line_walker
{
    world w;
    critter* npc;
    usize idx;
    Ns frame;

    line_walker() : w{world()}
    {
        object_id id = 0;
        npc = &*w.ensure_player_character(id, make_proto(1.f));
        idx = npc->index();
        frame = Second / npc->atlas->info().fps;
    }

    void place(point pt)
    {
        npc->teleport_to(idx, pt, rotation_COUNT);
        npc->delta = {};
    }

    critter::move_result step(point from, point dest, u32 nframes = 1)
    {
        dt = frame * nframes;
        return npc->move_toward(idx, dt, from, dest);
    }

    Ns dt;
};

void test_move_toward_line()
{
    line_walker L;
    struct segment { Vector2i vec; rotation r; };
    // 57/137 is just over tan 22.5°, 56/137 just under. Both cross into chunk (1, 0).
    for (auto [vec, r] : { segment{{137, 57}, rotation::SE}, segment{{137, 56}, rotation::E},
                           segment{{-23, -71}, rotation::N}, segment{{-50, 61}, rotation::SW} })
    {
        const auto from = point{{0, 0, 0}, {14, 14}, {3, -5}}, dest = from + vec;
        const auto line = Raycast::bresenham_line{{}, vec};
        L.place(from);
        u32 frames = 0, k = 0;
        while (L.npc->position() != dest)
        {
            fm_assert(frames++ < 1000);
            const auto res = L.step(from, dest);
            fm_assert(!res.blocked);
            const auto px = L.npc->position() - from;
            const auto k2 = line.step_of(px);
            fm_assert_equal(line.point_at(k2), px);
            fm_assert(k2 >= k);
            k = k2;
        }
        fm_assert(L.npc->r == r);
        const auto len = Vector2(vec).length();
        fm_assert(Math::abs(float(frames) - Math::ceil(len)) <= 1);
        fm_assert(!L.step(from, dest).moved);

        L.place(from);
        const auto res = L.step(from, dest, (u32)Math::ceil(len) + 50);
        fm_assert(res.moved && !res.blocked && L.npc->position() == dest);
        fm_assert(L.dt >= L.frame * 50u && L.dt < L.frame * 51u);
    }
}

void test_move_toward_line_blocked()
{
    line_walker L;
    constexpr auto ch = chunk_coords_{0, 0, 0};
    scenery_proto p;
    p.atlas       = loader.invalid_scenery_atlas().proto->atlas;
    p.subtype     = generic_scenery_proto{};
    p.bbox_offset = {};
    p.bbox_size   = Vector2ub{20, 20};
    p.pass        = pass_mode::blocked;
    L.w.make_scenery(L.w.make_id(), {ch, {5, 3}}, move(p));
    L.w[ch].mark_modified();

    const auto from = point{ch, {2, 2}, {}}, dest = from + Vector2i{300, 130};
    const auto origin = point{ch, {}, {}};
    const auto self_id = L.npc->id;
    const auto pred = [self_id](const chunk&, collision_data x) {
        return x.id == self_id ? path_search_continue::pass : path_search_continue::blocked;
    };
    const auto line = Raycast::bresenham_line{from - origin, dest - origin};
    const auto expected = find_swept_collider(L.w, ch, line, 0, line.steps(),
                                              Vector2ui(L.npc->bbox_size), pred);
    fm_assert(expected.has_collider && expected.step > 1);

    L.place(from);
    critter::move_result res{};
    for (auto i = 0u; i < 1000 && !res.blocked; i++)
        res = L.step(from, dest);
    fm_assert(res.blocked && !res.displaced);
    fm_assert_equal(line.point_at(expected.step - 1), L.npc->position() - origin);
    const auto stopped = L.npc->position();
    bool blocked = false;
    for (auto i = 0; i < 2; i++)
    {
        const auto again = L.step(from, dest);
        fm_assert(!again.moved);
        blocked |= again.blocked;
    }
    fm_assert(blocked && L.npc->position() == stopped);

    L.place(from);
    res = L.step(from, dest, 400);
    fm_assert(res.blocked && res.moved);
    fm_assert(L.npc->position() == stopped);
}

void test_move_toward_line_displaced()
{
    line_walker L;
    const auto from = point{{0, 0, 0}, {4, 4}, {}}, dest = from + Vector2i{137, 57};
    L.place(from);
    for (auto i = 0; i < 10; i++)
        (void)L.step(from, dest);
    // same x as a line pixel, one row below it
    const auto off = L.npc->position() + Vector2i{0, 1};
    L.npc->teleport_to(L.idx, off, rotation_COUNT);
    const auto res = L.step(from, dest);
    fm_assert(res.displaced && res.blocked && !res.moved);
    fm_assert(L.npc->position() == off);
}

struct script_walker
{
    astar A;
    world w;
    bptr<critter> npc;
    Ns frame;

    script_walker() : w{world()}
    {
        for (i16 j = -1; j <= 1; j++)
            for (i16 i = -1; i <= 1; i++)
                (void)w[chunk_coords_{i, j, 0}];
        object_id id = 0;
        npc = w.ensure_player_character(id, make_proto(1.f));
        frame = Second / npc->atlas->info().fps;
        w.init_scripts();
    }

    ~script_walker() { w.finish_scripts(); }

    void place(point pt)
    {
        auto i = npc->index();
        npc->teleport_to(i, pt, rotation_COUNT);
        npc->delta = {};
    }

    path_search_result find_path(point from, point to, bool smooth)
    {
        const auto size = npc->circumscribed_bbox_size();
        auto res = A.Dijkstra(w, from, to, 4096, size, Search::blocks_all_but(npc->id));
        fm_assert(res.is_found());
        if (smooth)
            fm_assert(A.string_pull(w, res, size, Search::blocks_all_but(npc->id)));
        return res;
    }

    void walk(path_search_result res) { npc->script.do_reassign(critter_script::make_walk_script(move(res)), npc); }
    void update(u32 nframes = 1) { auto i = npc->index(); npc->update(npc, i, frame * nframes); }

    u32 walk_to_end()
    {
        u32 frames = 0;
        while (npc->last_walk == critter::walk_result::none)
        {
            fm_assert(frames++ < 2000);
            update();
        }
        return frames;
    }
};

// Paths and walk targets have z offset 0, so a raised critter must arrive by x and y and keep its z offset.
void test_walk_raised()
{
    constexpr auto ch = chunk_coords_{0, 0, 0};
    constexpr u8 z = 37;
    const auto from = point{ch, {2, 6}, {}, z}, to = point{ch, {12, 9}, {5, -3}};
    for (auto mode = 0u; mode < 3; mode++)
    {
        script_walker W;
        W.place(from);
        if (mode == 0)
            W.npc->script.do_reassign(critter_script::make_walk_script(to), W.npc);
        else
            W.walk(W.find_path(from, to, mode == 2));
        W.walk_to_end();
        fm_assert(W.npc->last_walk == critter::walk_result::arrived);
        fm_assert(W.npc->position() == point::from_coord(to.coord(), to.offset(), z));
        fm_assert(point::is_equal_ignoring_z_offset(W.npc->position(), to) && W.npc->position() != to);
    }
}

bool on_segment(point a, point b, point p)
{
    const auto origin = point{a.chunk3(), {}, {}};
    const auto line = Raycast::bresenham_line{a - origin, b - origin};
    for (auto k = 0u; k <= line.steps(); k++)
        if (line.point_at(k) == p - origin)
            return true;
    return false;
}

void test_walk_smoothed()
{
    constexpr auto ch = chunk_coords_{0, 0, 0};
    script_walker W;
    scenery_proto p;
    p.atlas     = loader.invalid_scenery_atlas().proto->atlas;
    p.subtype   = generic_scenery_proto{};
    p.bbox_size = Vector2ub{40, 40};
    p.pass      = pass_mode::blocked;
    W.w.make_scenery(W.w.make_id(), {ch, {7, 6}}, move(p));
    W.w[ch].mark_modified();

    const auto from = point{ch, {2, 6}, {}}, to = point{ch, {12, 6}, {}};
    W.place(from);
    auto res = W.find_path(from, to, true);
    const auto smoothed = std::as_const(res).smoothings();
    Array<point> sp;
    arrayReserve(sp, smoothed.size());
    for (const auto& x : smoothed)
        arrayAppend(sp, x.pt);
    fm_assert(sp.size() == 4);
    float len = 0;
    for (const auto& [a, b] : pairwise(sp))
        len += Vector2(b - a).length();

    W.walk(move(res));
    u32 frames = 0, seg = 0;
    while (W.npc->last_walk == critter::walk_result::none)
    {
        fm_assert(frames++ < 2000);
        W.update();
        while (!on_segment(sp[seg], sp[seg+1], W.npc->position()))
        {
            seg++;
            fm_assert(seg + 1 < sp.size());
        }
    }
    fm_assert(W.npc->last_walk == critter::walk_result::arrived);
    fm_assert(W.npc->position() == to && !W.npc->moves.AUTO);
    fm_assert(float(frames) >= len - 1 && float(frames) <= Math::ceil(len) + float(sp.size()));

    W.place(from);
    W.walk(W.find_path(from, to, false));
    const auto raw_frames = W.walk_to_end();
    fm_assert(W.npc->last_walk == critter::walk_result::arrived && W.npc->position() == to);
    fm_assert(frames < raw_frames);

    W.place(from);
    W.walk(W.find_path(from, to, true));
    W.update(frames + 50);
    fm_assert(W.npc->last_walk == critter::walk_result::arrived && W.npc->position() == to);
}

// The path is found without critters, so one standing on the segment stops the walk.
void test_walk_smoothed_blocked()
{
    constexpr auto ch = chunk_coords_{0, 0, 0};
    script_walker W;
    const auto from = point{ch, {2, 3}, {}}, to = point{ch, {13, 8}, {5, -3}};
    W.place(from);
    auto res = W.find_path(from, to, true);
    fm_assert(std::as_const(res).smoothings().size() == 2);

    const auto mid = from + (to - from) / 2;
    auto proto = make_proto(1.f);
    proto.playable = false;
    proto.offset = mid.offset();
    const auto other = W.w.make_object<critter>(W.w.make_id(), mid.coord(), move(proto));

    const auto origin = point{ch, {}, {}};
    const auto line = Raycast::bresenham_line{from - origin, to - origin};
    const auto self_id = W.npc->id;
    const auto pred = [self_id](const chunk&, collision_data x) {
        return x.id == self_id ? path_search_continue::pass : path_search_continue::blocked;
    };
    const auto expected = find_swept_collider(W.w, ch, line, 0, line.steps(), Vector2ui(W.npc->bbox_size), pred);
    fm_assert(expected.has_collider && expected.collider.id == other->id && expected.step > 1);

    W.walk(move(res));
    (void)W.walk_to_end();
    fm_assert(W.npc->last_walk == critter::walk_result::blocked && !W.npc->moves.AUTO);
    fm_assert_equal(line.point_at(expected.step - 1), W.npc->position() - origin);
}

void test_walk_smoothed_displaced()
{
    constexpr auto ch = chunk_coords_{0, 0, 0};
    script_walker W;
    const auto from = point{ch, {2, 3}, {}}, to = point{ch, {13, 8}, {5, -3}};
    W.place(from);
    auto res = W.find_path(from, to, true);
    fm_assert(std::as_const(res).smoothings().size() == 2);
    W.walk(move(res));
    for (auto i = 0; i < 10; i++)
        W.update();
    fm_assert(W.npc->last_walk == critter::walk_result::none);

    // the line is x-major, so one row below its pixel is off it
    const auto off = W.npc->position() + Vector2i{0, 1};
    W.place(off);
    W.update();
    fm_assert(W.npc->last_walk == critter::walk_result::displaced && !W.npc->moves.AUTO);
    fm_assert(W.npc->position() == off);
}

void test_walk_interrupted()
{
    constexpr auto ch = chunk_coords_{0, 0, 0};
    script_walker W;
    const auto from = point{ch, {2, 3}, {}}, to = point{ch, {13, 8}, {5, -3}};
    W.place(from);
    W.npc->last_walk = critter::walk_result::blocked;
    W.walk(W.find_path(from, to, true));
    fm_assert(W.npc->last_walk == critter::walk_result::none);
    for (auto i = 0; i < 10; i++)
        W.update();
    W.npc->set_keys(true, false, false, false);
    W.update();
    fm_assert(!W.npc->moves.AUTO && W.npc->last_walk == critter::walk_result::none);
}

void add_blocker(world& w, Vector2i min, Vector2i size)
{
    scenery_proto p;
    p.atlas       = loader.invalid_scenery_atlas().proto->atlas;
    p.subtype     = generic_scenery_proto{};
    p.bbox_offset = Vector2b(min + size/2 - Vector3i(walk_start).xy());
    p.bbox_size   = Vector2ub(size);
    p.pass        = pass_mode::blocked;
    w.make_scenery(w.make_id(), walk_start.coord(), move(p));
}

critter& make_odd_critter(world& w, Vector2i size, rotation r)
{
    object_id id = 0;
    auto proto = make_proto(1.f);
    proto.bbox_size = Vector2ub(size);
    auto& npc = *w.ensure_player_character(id, move(proto));
    auto idx = npc.index();
    npc.teleport_to(idx, walk_start, r);
    return npc;
}

// Turning keeps a square box's {min, max}, so a critter boxed in flush can face every way.
void test_turn_boxed_in()
{
    for (const auto size : { Vector2i{23, 23}, Vector2i{25, 25}, Vector2i{23, 25} })
    {
        auto w = world();
        auto& npc = make_odd_critter(w, size, rotation::N);
        auto idx = npc.index();
        const auto lo = Vector3i(walk_start).xy() - size/2, hi = lo + size;
        constexpr auto t = 8;
        add_blocker(w, {lo.x() - t, lo.y() - t}, {size.x() + 2*t, t});
        add_blocker(w, {lo.x() - t, hi.y()}, {size.x() + 2*t, t});
        add_blocker(w, {lo.x() - t, lo.y()}, {t, size.y()});
        add_blocker(w, {hi.x(), lo.y()}, {t, size.y()});
        w[walk_start.chunk3()].mark_modified();
        fm_assert(npc.can_move_to({}));

        const auto frame = Second / npc.atlas->info().fps;
        for (auto i = 0u; i < (u32)rotation_COUNT; i++)
        {
            const auto r = rotation(i), r0 = npc.r;
            const bool same_box = size.x() == size.y() || i/2 % 2 == 0;
            fm_assert(npc.can_rotate(r) == same_box);
            npc.update_movement(idx, frame, r);
            fm_assert(npc.r == (same_box ? r : r0));
            fm_assert_equal(walk_start, npc.position());
        }
    }
}

// An odd box's extra pixel is on +x/+y. Walking into a blocker ends flush against it on every side.
void test_walk_flush()
{
    constexpr auto gap = 37, t = 8;
    for (const auto size0 : { Vector2i{23, 23}, Vector2i{25, 25}, Vector2i{23, 25}, Vector2i{24, 24} })
        for (const auto& [r, dir] : { std::pair{rotation::N, Vector2i{0, -1}}, std::pair{rotation::E, Vector2i{1, 0}},
                                      std::pair{rotation::S, Vector2i{0, 1}}, std::pair{rotation::W, Vector2i{-1, 0}} })
        {
            auto w = world();
            auto& npc = make_odd_critter(w, size0, r);
            auto idx = npc.index();
            const auto size = Vector2i(npc.bbox_size);
            const auto lo = Vector3i(walk_start).xy() - size/2, hi = lo + size;
            const auto across = Vector2i{dir.y() != 0 ? 1 : 0, dir.x() != 0 ? 1 : 0};
            const auto len = across*(Vector2i{2*t} + size) + (Vector2i{1} - across)*t;
            const auto start = lo - across*t;
            const auto min = dir.x() > 0 ? Vector2i{hi.x() + gap, start.y()}
                           : dir.x() < 0 ? Vector2i{lo.x() - gap - t, start.y()}
                           : dir.y() > 0 ? Vector2i{start.x(), hi.y() + gap}
                           :               Vector2i{start.x(), lo.y() - gap - t};
            add_blocker(w, min, len);
            w[walk_start.chunk3()].mark_modified();

            const auto frame = Second / npc.atlas->info().fps;
            for (auto i = 0u; i < 3*gap; i++)
                npc.update_movement(idx, frame, r);
            fm_assert_equal(walk_start + dir*gap, npc.position());
        }
}

// The 32 px box fits the 40 px gap centred, but facing S it sits 16 px west and hits the wall.
void test_walk_bbox_offset()
{
    for (const bool smooth : { false, true })
    {
        script_walker W;
        add_blocker(W.w, {292, 502}, {200, 20});
        add_blocker(W.w, {532, 502}, {200, 20});
        W.w[walk_start.chunk3()].mark_modified();
        const auto from = walk_start + Vector2i{0, -192}, to = walk_start + Vector2i{0, 192};
        W.place(from);
        W.npc->set_bbox(W.npc->offset, Vector2b{16, 0}, W.npc->bbox_size, W.npc->pass);
        W.walk(W.find_path(from, to, smooth));
        (void)W.walk_to_end();
        fm_assert(W.npc->last_walk == critter::walk_result::arrived && W.npc->position() == to);
    }
}

void test_player_character_id_lowest()
{
    auto w = world();
    auto p = world::make_player_proto();
    auto a = w.make_object<critter>(w.make_id(), {{0, 0, 0}, {1, 1}}, critter_proto{p});
    auto b = w.make_object<critter>(w.make_id(), {{0, 0, 0}, {2, 2}}, critter_proto{p});
    fm_assert(a->id < b->id);

    object_id id = 0;
    auto C = w.ensure_player_character(id);
    fm_assert(C->id == id);
    fm_assert(id == a->id);
}

} // namespace

} // namespace floormat::Run

namespace floormat {

void Test::test_critter()
{
    using namespace floormat::Run;

    const bool is_noisy = !Start{}.quiet;
    if (is_noisy)
        DBG << "";

    test1("dt=16.667 accel=1",   constantly(Millisecond * 16.667),    1, Grace::default_max_steps);
    test1("dt=16.667 accel=2",   constantly(Millisecond * 16.667),    2, Grace::default_max_steps);
    test1("dt=16.667 accel=5",   constantly(Millisecond * 16.667),    5, Grace::default_max_steps);
    test1("dt=16.667 accel=0.5", constantly(Millisecond * 16.667),  0.5, Grace::default_max_steps*2);
    test1("dt=33.334 accel=1",   constantly(Millisecond * 33.334),    1, Grace::default_max_steps);
    test1("dt=33.334 accel=2",   constantly(Millisecond * 33.334),    2, Grace::default_max_steps);
    test1("dt=33.334 accel=5",   constantly(Millisecond * 33.334),    5, Grace::default_max_steps);
    test1("dt=33.334 accel=10",  constantly(Millisecond * 33.334),   10, Grace::default_max_steps);
    test1("dt=50.000 accel=1",   constantly(Millisecond * 50.000),    1, Grace::default_max_steps);
    test1("dt=50.000 accel=2",   constantly(Millisecond * 50.000),    2, Grace::default_max_steps);
    test1("dt=50.000 accel=5",   constantly(Millisecond * 50.000),    5, Grace::default_max_steps);
    test1("dt=100.00 accel=1",   constantly(Millisecond * 100.00),    1, Grace::default_max_steps);
    test1("dt=100.00 accel=2",   constantly(Millisecond * 100.00),    2, Grace::default_max_steps);
    test1("dt=100.00 accel=0.5", constantly(Millisecond * 100.00),  0.5, Grace::default_max_steps);
    test1("dt=200.00 accel=1",   constantly(Millisecond * 200.00),    1, Grace::default_max_steps);
    test1("dt=1.0000 accel=1",   constantly(Millisecond * 1.0000),    1, Grace::very_slow_max_steps);
    test1("dt=1.0000 accel=0.5", constantly(Millisecond * 1.0000),  0.5, Grace::very_slow_max_steps);

    test2("dt=16.667 accel=1",   constantly(Millisecond * 16.667),    1, Grace::default_max_steps*5);
    test2("dt=16.667 accel=2",   constantly(Millisecond * 16.667),    2, Grace::default_max_steps*3);
    test2("dt=16.667 accel=5",   constantly(Millisecond * 16.667),    5, Grace::default_max_steps);
    test2("dt=16.667 accel=0.5", constantly(Millisecond * 16.667),  0.5, Grace::slow_max_steps);
    test2("dt=33.334 accel=1",   constantly(Millisecond * 33.334),    1, Grace::default_max_steps*2);
    test2("dt=33.334 accel=2",   constantly(Millisecond * 33.334),    2, Grace::default_max_steps);
    test2("dt=33.334 accel=5",   constantly(Millisecond * 33.334),    5, Grace::default_max_steps);
    test2("dt=33.334 accel=10",  constantly(Millisecond * 33.334),   10, Grace::default_max_steps);
    test2("dt=50.000 accel=1",   constantly(Millisecond * 50.000),    1, Grace::default_max_steps);
    test2("dt=50.000 accel=2",   constantly(Millisecond * 50.000),    2, Grace::default_max_steps);
    test2("dt=50.000 accel=5",   constantly(Millisecond * 50.000),    5, Grace::default_max_steps);
    test2("dt=100.00 accel=1",   constantly(Millisecond * 100.00),    1, Grace::default_max_steps);
    test2("dt=100.00 accel=2",   constantly(Millisecond * 100.00),    2, Grace::default_max_steps);
    test2("dt=100.00 accel=0.5", constantly(Millisecond * 100.00),  0.5, Grace::default_max_steps);
    test2("dt=200.00 accel=1",   constantly(Millisecond * 200.00),    1, Grace::default_max_steps);
    test2("dt=1.0000 accel=1",   constantly(Millisecond * 1.0000),    1, Grace::very_slow_max_steps);
    test2("dt=1.0000 accel=0.5", constantly(Millisecond * 1.0000),  0.5, Grace::very_slow_max_steps);

    test3("dt=16.667 accel=50 r=E  no-unroll=false", constantly(Millisecond * 16.667), 50, E , false);
    test3("dt=16.667 accel=50 r=NE no-unroll=false", constantly(Millisecond * 16.667), 50, NE, false);
    test3("dt=16.667 accel=50 r=E  no-unroll=true",  constantly(Millisecond * 16.667), 50, E , true);
    test3("dt=16.667 accel=50 r=NE no-unroll=true",  constantly(Millisecond * 16.667), 50, NE, true);

    test_dt_invariance();
    test_diag_leftover_to_cardinal();
    test_unspent_dt_tiny_speed();
    test_speed_zero_stays();
    test_fps_zero_stays();
    test_missing_atlas_walks();
    test_delta_range();
    test_alloc_ticks_clamp();
    test_speed_huge();
    test_move_toward_line();
    test_move_toward_line_blocked();
    test_move_toward_line_displaced();
    test_walk_smoothed();
    test_walk_smoothed_blocked();
    test_walk_smoothed_displaced();
    test_walk_interrupted();
    test_turn_boxed_in();
    test_walk_flush();
    test_walk_bbox_offset();
    test_walk_raised();
    test_player_character_id_lowest();

    if (is_noisy)
    {
        std::fputc('\t', stdout);
        std::fflush(stdout);
    }
}

} // namespace floormat
