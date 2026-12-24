#include "app.hpp"
#include "src/spritebatch.hpp"
#include "src/quads.hpp"
#include "src/sprite-list.hpp"
#include "src/scratch-sprite-list.hpp"
#include "src/hole.hpp"
#include "src/scenery-proto.hpp"
#include "src/scenery.hpp"
#include "src/tile-image.hpp"
#include "src/world.hpp"
#include "loader/loader.hpp"
#include "src/hwy.hpp"
#include "src/depth.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/enumerate.hpp"
#include "compat/limits.hpp"
#include "compat/stl/algorithm/ranges_sort.hpp"
#include "compat/zip.hpp"
#include <vector>
#include <bit>
#include <utility>
#include <hwy/targets.h>
#include <cr/ArrayView.h>

namespace floormat::Test {

namespace {

constexpr Quads::vertexes dummy_quad{};

// Sortedness and permutation are both satisfied by garbage when depths tie, so the third
// check is what pins the merge down: a run's elements must keep their relative order.
struct fixture
{
    SpriteBatch sb;
    std::vector<u32> depths;      // by emission index
    std::vector<u32> run_of;   // by emission index
    std::vector<u32> rank_of;  // by emission index, ascending depth within its run
    u32 nruns = 0;
    bool ranks_defined = true;      // false once some run has a repeated depth

    // Emitted in descending depth, so the sort has real work to do.
    void add_run(std::vector<u32> run)
    {
        std::ranges::sort(run, std::greater<>{});
        emit_run(run, true);
    }

    // Already ascending and emitted with end_chunk<false> — the static scenery path, where
    // the run is sorted at build time and SpriteBatch is told to trust it.
    void add_presorted_run(std::vector<u32> run)
    {
        std::ranges::sort(run);
        emit_run(run, false);
    }

    void add_empty_run(bool do_sort)
    {
        sb.begin_chunk(0);
        do_sort ? sb.end_chunk<true>() : sb.end_chunk<false>();
    }

    void add_list(SpriteList& list)
    {
        for (const auto& [i, depth] : enumerate(list.Depths))
        {
            depths.push_back(depth);
            run_of.push_back(nruns);
            rank_of.push_back(i);
        }
        sb.emit(list);
        if (list.size())
            nruns++;
    }

    void emit_run(const std::vector<u32>& run, bool do_sort)
    {
        const auto first = (u32)depths.size();
        sb.begin_chunk((u32)run.size());
        for (u32 d : run)
        {
            sb.emit(dummy_quad, d);
            depths.push_back(d);
            run_of.push_back(nruns);
            rank_of.push_back(0);
        }
        do_sort ? sb.end_chunk<true>() : sb.end_chunk<false>();

        // Rank by ascending depth within the run. ranges::sort is not stable, so a repeated
        // depth leaves the post-sort order unspecified and ranks become meaningless.
        std::vector<u32> by_depth;
        for (auto i = first; i < (u32)depths.size(); i++)
            by_depth.push_back(i);
        std::ranges::sort(by_depth, [&](u32 a, u32 b) { return depths[a] < depths[b]; });
        for (auto i = 0u; i < by_depth.size(); i++)
        {
            rank_of[by_depth[i]] = i;
            if (i > 0 && depths[by_depth[i-1]] == depths[by_depth[i]])
                ranks_defined = false;
        }
        if (!run.empty())
            nruns++;
    }

    void check(bool do_sort = true)
    {
        sb.sort_vertex_buffer(do_sort);
        const auto order = sb.merged_order();
        fm_assert(order.size() == depths.size());

        std::vector<bool> seen(depths.size(), false);
        std::vector<u32> next_rank(nruns, 0);

        for (const auto& [i, j] : enumerate(order))
        {
            fm_assert(j < depths.size());
            fm_assert(!seen[j]); // a repeated index means some other element was dropped
            seen[j] = true;

            if (do_sort && i > 0)
            {
                fm_assert(depths[order[i-1]] <= depths[j]);
                // Ties draw in emission order, across runs too.
                if (depths[order[i-1]] == depths[j])
                    fm_assert(order[i-1] < j);
            }

            if (do_sort && ranks_defined)
            {
                // Runs interleave, but each one must be consumed front to back.
                auto& r = next_rank[run_of[j]];
                fm_assert(rank_of[j] == r);
                r++;
            }
        }
        for (auto b : seen)
            fm_assert(b);
        check_stable(do_sort, order);
        reset();
    }

    // unsort_vertex_buffer has to restore every input the merge reads, so a second pass over
    // the same batch must reproduce the first one exactly.
    void check_stable(bool do_sort, ArrayView<const u32> order)
    {
        const std::vector<u32> first(order.begin(), order.end());
        sb.unsort_vertex_buffer();
        sb.sort_vertex_buffer(do_sort);
        const auto again = sb.merged_order();
        fm_assert(again.size() == first.size());
        for (const auto& [a, f] : zip(again, first))
            fm_assert(a == f);
    }

    // Every run emitted with end_chunk<false> leaves sort_indexes untouched. That identity
    // is what draw()'s direct path relies on when it draws the vertexes in emission order.
    void check_identity()
    {
        sb.sort_vertex_buffer(false);
        const auto order = sb.merged_order();
        fm_assert(order.size() == depths.size());
        for (const auto& [i, x] : enumerate(order))
            fm_assert(x == i);
        reset();
    }

    void reset()
    {
        sb.clear();
        depths.clear();
        run_of.clear();
        rank_of.clear();
        nruns = 0;
        ranks_defined = true;
    }
};

// Every strictly increasing run of length 1..max_len over {1 .. alphabet}. Strictly
// increasing keeps within-run ranks well defined; ties across runs are what the merge
// has to get right, and the k-tuple enumeration below covers those exhaustively.
std::vector<std::vector<u32>> enumerate_runs(u32 alphabet, u32 max_len)
{
    std::vector<std::vector<u32>> out;
    for (u32 mask = 1; mask < 1u << alphabet; mask++)
    {
        if ((u32)std::popcount(mask) > max_len)
            continue;
        std::vector<u32> v;
        for (auto i = 0u; i < alphabet; i++)
            if (mask & 1u << i)
                v.push_back(i + 1);
        out.push_back(std::move(v));
    }
    return out;
}

void test_exhaustive(u32 k, u32 alphabet, u32 max_len)
{
    const auto runs = enumerate_runs(alphabet, max_len);
    const auto n = (u32)runs.size();
    std::vector<u32> sel(k, 0);
    fixture f;

    for (;;)
    {
        for (auto r : sel)
            f.add_run(runs[r]);
        f.check();

        u32 i = 0;
        for (; i < k; i++)
        {
            if (++sel[i] < n)
                break;
            sel[i] = 0;
        }
        if (i == k)
            return;
    }
}

// Distinct primes, so no two runs exhaust on the same iteration.
constexpr inline u32 run_lengths[] = { 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41 };

// Interleaved changes the winning run on every pop, blocked on k of them.
enum class layout : u8 { interleaved, blocked, one_dominant, reverse_blocked };

std::vector<u32> make_run(layout kind, u32 run, u32 len)
{
    std::vector<u32> v;
    v.reserve(len);
    for (auto i = 0u; i < len; i++)
        switch (kind)
        {
        case layout::interleaved:     v.push_back(1 + i * 64 + run); break;
        case layout::blocked:         v.push_back(1 + run * 4096 + i); break;
        // Runs exhaust in the reverse of tree order, so the sentinel propagates up from
        // the last leaf rather than the first.
        case layout::reverse_blocked: v.push_back(1 + (64 - run) * 4096 + i); break;
        // One dense run spanning everything, the rest sparse — the clustered-scenery case.
        case layout::one_dominant:    v.push_back(1 + (run == 0 ? i : i * 512 + run)); break;
        }
    return v;
}

void test_layout(layout kind, u32 k)
{
    fixture f;
    for (auto i = 0u; i < k; i++)
        f.add_run(make_run(kind, i, run_lengths[i % (u32)std::size(run_lengths)]));
    f.check();
}

SpriteList make_list(u32 count, u32 first)
{
    SpriteList list;
    list.reserve(count);
    for (auto i = 0u; i < count; i++)
        list.add(dummy_quad, first + 4 * i);
    return list;
}

void test_emit_list()
{
    auto odd = make_list(37, 1), even = make_list(23, 2), empty = make_list(0, 0);
    fixture f;
    f.add_list(odd);
    f.add_run({43, 7, 123});
    f.add_list(empty);
    f.add_list(even);
    f.check();

    f.add_list(odd);
    f.add_list(even);
    f.check_identity();
}

void test_assign_scratch_list()
{
    SpriteList list;
    for (auto count : { 37u, 0u, 23u, 101u })
    {
        ScratchSpriteList scratch;
        for (auto i = 0u; i < count; i++)
        {
            auto quad = dummy_quad;
            for (auto k = 0u; k < Quads::vertexes_per_quad; k++)
                quad[k].depth = 7*i + k;
            scratch.add(quad, 1009 + 3*i);
        }
        list.assign(scratch);
        fm_assert_equal(count, list.size());
        fm_assert_equal(count, (u32)list.Depths.size());
        for (auto i = 0u; i < count; i++)
        {
            fm_assert_equal(1009 + 3*i, list.Depths[i]);
            for (auto k = 0u; k < Quads::vertexes_per_quad; k++)
                fm_assert_equal(7*i + k, list.Vertexes[i][k].depth);
        }
    }
}

void test_rebuild_chunk_meshes()
{
    auto w = world();
    constexpr chunk_coords_ C{0, 0, 0};
    auto& c = w[C];

    const auto num_wall_quads = [&] {
        SpriteBatch sb;
        c.ensure_passability();
        c.ensure_wall_mesh(sb);
        return (u32)sb.merged_order().size();
    };
    const auto wall = wall_image_proto{loader.wall_atlas("concrete1"), 0};
    c.set_wall_north({ 5, 9}, wall);
    c.set_wall_west ({ 5, 9}, wall);
    c.set_wall_north({10, 3}, wall);
    c.set_wall_west ({11, 3}, wall);
    const auto wall_quads = num_wall_quads();
    fm_assert(wall_quads >= 4);
    fm_assert_equal(wall_quads, num_wall_quads());
    c.mark_walls_modified();
    fm_assert_equal(wall_quads, num_wall_quads());

    const auto add_hole = [&](local_coords tile, Vector2b offset, Vector2ub bbox_size, u8 z_offset, u8 height) {
        auto p = hole_proto{};
        p.offset = offset;
        p.bbox_size = bbox_size;
        p.z_offset = z_offset;
        p.height = height;
        return w.make_object<hole>(w.make_id(), global_coords{C, tile}, p);
    };
    const auto face_hole = add_hole({5, 9}, {-3, -29}, {23, 31}, 61, 53);
    const auto quads_with_face_hole = num_wall_quads();
    fm_assert(quads_with_face_hole > wall_quads);
    const auto corner_hole = add_hole({11, 3}, {-32, -32}, {43, 57}, 71, 29);
    fm_assert(num_wall_quads() > quads_with_face_hole);
    c.kill_object(*corner_hole, corner_hole->index());
    fm_assert_equal(quads_with_face_hole, num_wall_quads());
    c.kill_object(*face_hole, face_hole->index());
    fm_assert_equal(wall_quads, num_wall_quads());

    const auto num_scenery_quads = [&] {
        SpriteBatch sb;
        c.ensure_scenery_mesh(sb, false);
        return (u32)sb.merged_order().size();
    };
    const auto add_table = [&](local_coords tile) {
        return w.make_scenery(w.make_id(), {C, tile}, scenery_proto(loader.scenery("table1")));
    };
    const auto first = add_table({6, 6});
    const auto quads_per_table = num_scenery_quads();
    fm_assert(quads_per_table > 0);
    const auto second = add_table({9, 4});
    fm_assert_equal(2*quads_per_table, num_scenery_quads());
    fm_assert_equal(2*quads_per_table, num_scenery_quads());
    c.mark_scenery_modified();
    fm_assert_equal(2*quads_per_table, num_scenery_quads());
    c.kill_object(*second, second->index());
    fm_assert_equal(quads_per_table, num_scenery_quads());
    c.kill_object(*first, first->index());
    fm_assert_equal(0u, num_scenery_quads());
}

void run_cases()
{
    // Every cross-run tie pattern for small k. 14 distinct runs at k <= 4, 6 at k = 5.
    for (auto k : { 2u, 3u, 4u })
        test_exhaustive(k, 4, 3);
    test_exhaustive(5, 3, 2);

    // The ascent is `p = (k+i)/2; p /= 2`, so leaves sit at different depths depending on
    // where k falls relative to a power of two. Straddle every boundary up to 64.
    for (auto k : { 2u, 3u, 4u, 5u, 7u, 8u, 9u, 15u, 16u, 17u, 31u, 32u, 33u, 63u, 64u, 65u })
        for (auto kind : { layout::interleaved, layout::blocked, layout::one_dominant, layout::reverse_blocked })
            test_layout(kind, k);

    {   // k == 1 skips the merge, but from AVX2 up its run is unsorted; k == 0 means every
        // chunk was empty.
        fixture f;
        f.add_run({3, 1, 2});
        f.check();
        f.add_empty_run(true);
        f.add_empty_run(false);
        f.check();
    }

    {   // Empty chunks between real ones must not append a run bound. The merge assumes
        // nonempty runs and would read outside a zero-length one.
        fixture f;
        f.add_empty_run(true);
        f.add_run({5, 1});
        f.add_empty_run(true);
        f.add_empty_run(false);
        f.add_run({4, 2});
        f.add_empty_run(false);
        f.check();
    }

    {   // A run of length 1 exhausts on its first pop, which is where the merge must replay
        // the exhausted key rather than read past the run.
        fixture f;
        f.add_run({5});
        f.add_run({1, 2, 3});
        f.add_run({4});
        f.check();
    }

    {   // All runs length 1: every pop exhausts a run, so the tree is rebuilt from
        // sentinels on every iteration.
        fixture f;
        for (auto i = 0u; i < 17; i++)
            f.add_run({17 - i});
        f.check();
    }

    {   // Every element equal, so only the emission index orders them. Within-run ranks are
        // undefined.
        fixture f;
        for (auto i = 0u; i < 6; i++)
            f.add_run(std::vector<u32>(7, 42));
        fm_assert(!f.ranks_defined);
        f.check();
    }

    {   // Ties across runs only. Ranks stay defined, so this catches a merge that reorders
        // within a run while still emitting a sorted permutation.
        fixture f;
        for (auto i = 0u; i < 5; i++)
            f.add_run({1, 2, 3, 4});
        fm_assert(f.ranks_defined);
        f.check();
    }

    {   // The mixed scenery pass: dynamic runs closed by end_chunk<true>, static runs
        // pre-sorted and passed through. Both kinds feed the same sort.
        fixture f;
        f.add_run({10, 4, 7});
        f.add_presorted_run({2, 5, 8});
        f.add_run({9, 3});
        f.add_presorted_run({1, 6});
        f.check();
    }

    {   // do_sort = false at the batch level: vertices go out in input order regardless of
        // run count, and sort_indexes is left alone.
        fixture f;
        f.add_presorted_run({1, 2});
        f.add_presorted_run({3, 4});
        f.check_identity();

        // Same, but below AVX2 a sorted run in the middle permutes sort_indexes, so the direct
        // path must not be taken. Only sortedness is meaningless here, not the permutation.
        f.add_presorted_run({1, 2});
        f.add_run({9, 8});
        f.check(false);
    }

    {   // Depths from 1 to just below the merge's sentinel.
        fixture f;
        f.add_run({1, Depth::bias - 1, Depth::bias});
        f.add_run({2, Depth::bias + 1, limits<u32>::max - 1});
        f.add_run({limits<u32>::max - 2, 3});
        f.check();
    }

    test_emit_list();
}

} // namespace

void test_spritebatch()
{
    test_assign_scratch_list();
    test_rebuild_chunk_meshes();

    // Forcing SSE4 takes the loser-tree merge. The native target takes vqsort from AVX2 up.
    const i64 native = hwy::SupportedTargets();
    for (const i64 forced : { 0LL, HWY_SSE4 })
    {
        if (forced && (forced & native) == 0)
            continue;
        hwy::SetSupportedTargetsForTest(forced);
        vqsort_refresh_targets();
        run_cases();
    }
    hwy::SetSupportedTargetsForTest(0);
    vqsort_refresh_targets();
}

} // namespace floormat::Test
