#include "critter-script-cover-point.hpp"
#include "grid-cover.hpp"
#include "grid-registry.hpp"
#include "collision.hpp"
#include "point.inl"
#include "intra-coord.inl"
#include "search.hpp"
#include "world.hpp"
#include "chunk.hpp"
#include "spatial-index.hpp"
#include "compat/floor-divmod.hpp"
#include "compat/function-view.hpp"
#include "compat/scratch-buffer.inl"
#include "compat/stl/algorithm/sort.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <cr/GrowableArray.h>
#include <cr/Optional.h>
#include <mg/Range.h>

namespace floormat::Cover::Point {

namespace {

constexpr float octant_step = 2.f * Math::Constants<float>::pi() / (float)Grid::Cover::octant_count;

struct octant_pair
{
    u32 lo, hi;
};

// Grid::Cover::octant_direction() of each octant. Its distances run along integer cell steps, within 0.7° of
// k*octant_step, so a bearing near a multiple of octant_step can lie on either side of the octant's.
const std::array<Vector2, Grid::Cover::octant_count>& octant_dirs()
{
    static const auto dirs = [] {
        std::array<Vector2, Grid::Cover::octant_count> a;
        for (auto k = 0u; k < Grid::Cover::octant_count; k++)
            a[k] = Grid::Cover::octant_direction(k);
        return a;
    }();
    return dirs;
}

// The two octants whose bearings are on either side of v's.
octant_pair octants_around(Vector2 v)
{
    constexpr auto n = (u32)Grid::Cover::octant_count;
    const auto& dirs = octant_dirs();
    const auto k = (int)std::floor(std::atan2(v.y(), v.x()) / octant_step);
    auto lo = (u32)((k % (int)n + (int)n) % (int)n);
    const auto vd = Vector2d(v);
    // k*octant_step is off by under a step, so one step either way reaches the octant at or before v.
    if (Math::cross(Vector2d(dirs[lo]), vd) < 0)
        lo = (lo + n - 1) % n;
    else if (Math::cross(Vector2d(dirs[(lo + 1) % n]), vd) >= 0)
        lo = (lo + 1) % n;
    return { lo, (lo + 1) % n };
}

// Cells first to last, both included, on both axes.
struct cell_span
{
    Vector2i first, last;
};

struct candidate
{
    Vector2i center;
    float walk_dist;
    u32 blocker_px;
};

// A body position that find() tested without shifting it across axis.
struct tested_position
{
    Vector2i pos, axis;
    bool is_hidden;
};

struct cell_info
{
    bool hidden, blocked;
    u16 distance;
};

// a/d from the threat, d > 0
struct slope
{
    i64 a, d;
};

bool operator<(slope x, slope y) { return x.a*y.d < y.a*x.d; }

struct slope_range
{
    slope lo, hi;
};

// Pixel squares in doubled coordinates from the threat, so their half-pixel edges are odd integers.
struct square_box
{
    i64 d0, d1, a0, a1;
};

i64 floor_div(i64 x, i64 d)
{
    fm_debug_assert(d > 0);
    const auto q = x / d;
    return q - (x % d < 0);
}

slope_range slopes_of(const square_box& b)
{
    return { { b.a0, b.a0 > 0 ? b.d1 : b.d0 }, { b.a1, b.a1 > 0 ? b.d0 : b.d1 } };
}

enum class end_step : u8 { hidden, seen, stopped, };

// The exact tests of a body of q.body_size against the R-tree rects between it and q.threat. Positions are in
// whole px, as Vector3i(point).xy() gives them.
struct visibility_tests
{
    visibility_tests(world& w, const query& q, const Search::pred& pred);

    point to_point(Vector2i px) const { return q_pos + (px - P); }
    bool is_passable(Vector2i center) const;
    int reach(Vector2i dir) const;
    Vector2i threat_in_neighbor_octant(Vector2i pos, int octant_offset) const;
    void collect_rects(Vector2i qlo, Vector2i qhi, ScratchBuffer<Range2Di>& out) const;
    void collect_rects_between_threat_and_bodies(Vector2i lo, Vector2i hi, ScratchBuffer<Range2Di>& out) const;
    square_box body_at(Vector2i pos, Vector2i axis, Vector2i across, Vector2i threat) const;
    void build_runs(Vector2i threat, const square_box& body, int max_shift, Vector2i axis, Vector2i across,
                    ArrayView<Range2Di> rects);
    bool is_hidden(const square_box& body) const;
    bool is_hidden_by(Vector2i threat, Vector2i pos, Vector2i axis, ArrayView<Range2Di> rects);
    bool is_hidden_from_threat_in_neighbor_octants(Vector2i pos, Vector2i axis, ArrayView<Range2Di> rects);
    end_step end_test(Vector2i pos, Vector2i axis, Vector2i across);
    Vector2i move_spot_to_cover_end(Vector2i pos, Vector2i axis, Vector2i across);

    world& w;
    Search::pred pred;
    ScratchBuffer<slope_range> runs;
    ScratchBuffer<Range2Di> end_rects;
    point q_pos;
    Vector2i P, T;
    Vector2ui body_size;
    Vector2i body_lo, body_hi, ext_lo, ext_hi;
    int half, step_px;
    u32 max_cover_end_dist;
    // cos and sin of j octants, at j - 1, for j from 1 to half
    Vector2 octant_cos_sin[4];
};

visibility_tests::visibility_tests(world& w, const query& q, const Search::pred& pred) :
    w{w}, pred{pred}, q_pos{q.pos}, P{Vector3i(q.pos).xy()}, T{Vector3i(q.threat).xy()}, body_size{q.body_size},
    body_lo{Vector2i(q.body_size / 2u)}, body_hi{Vector2i(q.body_size) - body_lo},
    ext_lo{body_lo}, ext_hi{body_hi - Vector2i{1}}, half{(int)(q.octants/2u)},
    step_px{Math::max(1, (int)Math::min(q.body_size.x(), q.body_size.y())/2)},
    max_cover_end_dist{q.max_cover_end_dist}
{
    fm_assert(half <= (int)std::size(octant_cos_sin));
    for (auto j = 1; j <= half; j++)
        octant_cos_sin[j - 1] = { std::cos((float)j * octant_step), std::sin((float)j * octant_step) };
}

bool visibility_tests::is_passable(Vector2i center) const
{
    const auto pt = to_point(center);
    const auto min = Vector2(pt.intra().center_shifted() - body_lo);
    return Search::is_passable(w, pt.chunk3(), Range2D{min, min + Vector2(body_size)}, pred);
}

int visibility_tests::reach(Vector2i dir) const
{
    return Math::dot(Math::max(dir, Vector2i{0}), ext_hi) + Math::dot(Math::max(-dir, Vector2i{0}), ext_lo);
}

// Appends the rects that the box from qlo to qhi touches, doubled. The rects a ray skips are left out
// the same way.
void visibility_tests::collect_rects(Vector2i qlo, Vector2i qhi, ScratchBuffer<Range2Di>& out) const
{
    const auto z = q_pos.chunk3().z;
    const auto chunk_of = [](int px) { return floormat::floor_div(px + half_tile<int>, chunk_size<int>); };
    constexpr auto min_pass = (u64)pass_mode::shoot_through;
    // a rect overhangs into the next chunk at most
    for (auto cy = chunk_of(qlo.y()) - 1; cy <= chunk_of(qhi.y()) + 1; cy++)
        for (auto cx = chunk_of(qlo.x()) - 1; cx <= chunk_of(qhi.x()) + 1; cx++)
        {
            auto* c = w.at(chunk_coords_{(i16)cx, (i16)cy, z});
            if (!c)
                continue;
            const auto origin = Vector2i{cx, cy}*chunk_size<int>;
            c->rtree()->Search(qlo - origin, qhi - origin, [&](u64 data, const auto& r) {
                const auto x = std::bit_cast<collision_data>(data);
                const auto pmin = Vector2i(r.min()), pmax = Vector2i(r.max());
                if (x.pass < min_pass && (pmin < pmax).all()
                    && Search::without_critters(*c, x) != path_search_continue::pass)
                    out.push_back({(pmin + origin)*2 - Vector2i{1}, (pmax + origin)*2 - Vector2i{1}});
                return true;
            });
        }
}

// The threat's position after turning about pos by octant_offset octants, whose absolute value is from 1 to half.
Vector2i visibility_tests::threat_in_neighbor_octant(Vector2i pos, int octant_offset) const
{
    const auto v = Vector2(T - pos);
    const auto cos_sin = octant_cos_sin[Math::abs(octant_offset) - 1];
    const auto c = cos_sin.x(), s = octant_offset < 0 ? -cos_sin.y() : cos_sin.y();
    return pos + Vector2i(Math::round(Vector2{v.x()*c - v.y()*s, v.x()*s + v.y()*c}));
}

// Appends the rects that can hide a body centered from lo to hi, both included, from the threat at T or
// from its positions in the neighbor octants.
void visibility_tests::collect_rects_between_threat_and_bodies(Vector2i lo, Vector2i hi,
                                                               ScratchBuffer<Range2Di>& out) const
{
    auto min = Math::min(T, lo - ext_lo), max = Math::max(T, hi + ext_hi);
    // threat_in_neighbor_octant() is affine in pos but for its rounding, so the corners give its extremes.
    for (const auto corner : { lo, hi, Vector2i{lo.x(), hi.y()}, Vector2i{hi.x(), lo.y()} })
        for (auto j = 1; j <= half; j++)
            for (const auto k : { j, -j })
            {
                const auto t = threat_in_neighbor_octant(corner, k);
                min = Math::min(min, t);
                max = Math::max(max, t);
            }
    collect_rects(min - Vector2i{2}, max + Vector2i{2}, out);
}

square_box visibility_tests::body_at(Vector2i pos, Vector2i axis, Vector2i across, Vector2i threat) const
{
    const auto e = Math::dot(threat - pos, axis), c = Math::dot(pos - threat, across);
    return square_box{ 2*(e - reach(axis)) - 1, 2*(e + reach(-axis)) + 1,
                       2*(c - reach(-across)) - 1, 2*(c + reach(across)) + 1 };
}

// A ray aimed anywhere hits a rect when it touches a closed pixel square (bresenham_line::orthogonal_at).
// Only squares nearer than the body's near face surely come first. Open ranges let a grazing ray pass.
void visibility_tests::build_runs(Vector2i threat, const square_box& body, int max_shift, Vector2i axis,
                                  Vector2i across, ArrayView<Range2Di> rects)
{
    runs.clear();
    runs.resize(NoInit, (u32)rects.size());
    const auto body_slopes = slopes_of({ body.d0, body.d1, body.a0 - 2*max_shift, body.a1 + 2*max_shift });
    u32 n = 0;
    for (auto i = 0uz; i < rects.size(); i++)
    {
        const auto r = rects[i];
        const auto min = r.min() - threat*2, max = r.max() - threat*2;
        const auto da = (i64)Math::dot(-min, axis), db = (i64)Math::dot(-max, axis);
        // 1 is half a pixel, where the threat's own pixel ends
        const auto d0 = Math::max(Math::min(da, db), i64{1}), d1 = Math::min(Math::max(da, db), body.d0);
        if (d0 >= d1)
            continue;
        const auto s = slopes_of({ d0, d1, Math::dot(min, across), Math::dot(max, across) });
        // Slopes the body doesn't touch at any shift up to max_shift px can't hide it.
        if (s.hi < body_slopes.lo || body_slopes.hi < s.lo)
            continue;
        // This rect alone hides the body at every shift, so the others don't matter. It moves to the front
        // because it often hides the next body, or this one from the next threat.
        if (s.lo < body_slopes.lo && body_slopes.hi < s.hi)
        {
            for (auto j = i; j > 0; j--)
                rects[j] = rects[j-1];
            rects[0] = r;
            runs[0] = s;
            n = 1;
            break;
        }
        runs[n++] = s;
    }
    runs.resize(NoInit, n);
    std::sort(runs.begin(), runs.end(), [](const slope_range& a, const slope_range& b) { return a.lo < b.lo; });
    n = 0;
    for (const auto& s : runs)
    {
        // Runs that only touch merge too. A ray between them touches a pixel square nearer than the body.
        if (n && !(runs[n-1].hi < s.lo))
            runs[n-1].hi = runs[n-1].hi < s.hi ? s.hi : runs[n-1].hi;
        else
            runs[n++] = s;
    }
    runs.resize(NoInit, n);
}

bool visibility_tests::is_hidden(const square_box& body) const
{
    if (body.d0 <= 1)
        return false;
    const auto s = slopes_of(body);
    for (const auto& run : runs)
        if (run.lo < s.lo && s.hi < run.hi)
            return true;
    return false;
}

// True when threat sees no pixel of a body centered on pos, judged along axis and along the axis toward threat.
// rects holds collect_rects() over a box holding threat and the body, or over a larger one.
bool visibility_tests::is_hidden_by(Vector2i threat, Vector2i pos, Vector2i axis, ArrayView<Range2Di> rects)
{
    const auto seen_along = [&](Vector2i ax) {
        const auto ac = across_of(ax);
        const auto body = body_at(pos, ax, ac, threat);
        build_runs(threat, body, 0, ax, ac, rects);
        return !is_hidden(body);
    };
    const auto own = axis_toward(threat - pos);
    return !seen_along(axis) || own != axis && !seen_along(own);
}

// True when the threat, at its distance from pos in each of the q.octants/2 octants on either side of its own,
// sees no pixel of a body centered on pos and pushed along axis.
bool visibility_tests::is_hidden_from_threat_in_neighbor_octants(Vector2i pos, Vector2i axis,
                                                                 ArrayView<Range2Di> rects)
{
    for (auto j = 1; j <= half; j++)
        for (const auto k : { j, -j })
            if (!is_hidden_by(threat_in_neighbor_octant(pos, k), pos, axis, rects))
                return false;
    return true;
}

end_step visibility_tests::end_test(Vector2i pos, Vector2i axis, Vector2i across)
{
    const auto body = body_at(pos, axis, across, T);
    build_runs(T, body, 0, axis, across, end_rects);
    if (!is_hidden(body) || !is_hidden_from_threat_in_neighbor_octants(pos, axis, end_rects))
        return end_step::seen;
    return is_passable(pos) && !is_passable(pos + axis) ? end_step::hidden : end_step::stopped;
}

// The moved bodies can lie past the box of find()'s rects, so this collects its own.
Vector2i visibility_tests::move_spot_to_cover_end(Vector2i pos, Vector2i axis, Vector2i across)
{
    const auto m = (int)max_cover_end_dist;
    end_rects.clear();
    collect_rects_between_threat_and_bodies(pos - across*m, pos + across*m, end_rects);
    bool live[2] = { true, true };
    int lo[2] = { 0, 0 };
    for (auto tʹ = step_px; tʹ < m + step_px && (live[0] || live[1]); tʹ += step_px)
        for (auto i = 0u; i < 2; i++)
        {
            if (!live[i])
                continue;
            const auto t = Math::min(tʹ, m);
            const auto dir = i ? -across : across;
            const auto r = end_test(pos + dir*t, axis, across);
            if (r == end_step::stopped)
                live[i] = false;
            else if (r == end_step::hidden)
                lo[i] = t;
            else
            {
                auto a = lo[i], b = t;
                while (b - a > 1)
                {
                    const auto mid = (a + b)/2;
                    if (end_test(pos + dir*mid, axis, across) == end_step::hidden)
                        a = mid;
                    else
                        b = mid;
                }
                return pos + dir*a;
            }
        }
    return pos;
}

} // namespace

Vector2i axis_toward(Vector2i v)
{
    return Math::abs(v.x()) >= Math::abs(v.y()) ? Vector2i{v.x() > 0 ? 1 : -1, 0}
                                                : Vector2i{0, v.y() > 0 ? 1 : -1};
}

Vector2i across_of(Vector2i axis) { return Math::abs(Vector2i{axis.y(), axis.x()}); }

// A bearing halfway between octants k and k + 1 takes k + 1, mod Grid::Cover::octant_count.
u32 nearest_octant(Vector2 v)
{
    if (v.x() == 0 && v.y() == 0)
        return 0;
    constexpr auto n = (u32)Grid::Cover::octant_count;
    const auto& dirs = octant_dirs();
    const auto k0 = (int)std::floor(std::atan2(v.y(), v.x()) / octant_step + .5f);
    const auto k = (u32)((k0 % (int)n + (int)n) % (int)n);
    // The octants' bearings are off k*octant_step by under half a step, so the nearest is k or beside it.
    const auto next = (k + 1) % n, prev = (k + n - 1) % n;
    const auto vd = Vector2d(v);
    const auto d = Math::dot(Vector2d(dirs[k]), vd);
    if (Math::dot(Vector2d(dirs[next]), vd) >= d)
        return next;
    else if (Math::dot(Vector2d(dirs[prev]), vd) > d)
        return prev;
    else
        return k;
}

void nearest_tiles(u32 radius, Array<Vector2i>& out)
{
    fm_assert(radius <= 1u << 20);
    arrayClear(out);
    const auto n = (int)radius/tile_size_xy + 1;
    arrayReserve(out, (usize)((2*n + 1)*(2*n + 1)));
    for (auto y = -n; y <= n; y++)
        for (auto x = -n; x <= n; x++)
        {
            const auto gap = Math::max(Math::abs(Vector2i{x, y}*tile_size_xy) - Vector2i{half_tile<int>}, Vector2i{});
            if (point::distance_squared(gap) <= (u64)radius*radius)
                arrayAppend(out, Vector2i{x, y});
        }
    std::sort(out.begin(), out.end(), [](Vector2i a, Vector2i b) {
        if (a.dot() != b.dot())
            return a.dot() < b.dot();
        return a.y() != b.y() ? a.y() < b.y() : a.x() < b.x();
    });
}

struct finder::Impl
{
    Array<spot> spots;
};

finder::finder() = default;

finder::~finder() noexcept = default;

result finder::find(world& w, Grid::GridRegistry& pools, Grid::Cover::Params params,
                    const query& q, const Search::pred& pred, bool list_spots)
{
    auto& spots = impl->spots;
    fm_assert(q.pos.chunk3().z == q.threat.chunk3().z);
    // Odd, so the octants checked lie evenly on both sides of the nearest one.
    fm_assert(q.octants == 0 || q.octants % 2 == 1 && q.octants <= 9);
    if (list_spots)
    {
        arrayClear(spots);
        arrayReserve(spots, 16);
    }
    auto& cover_pool = pools.cover_pool(params);

    const auto ds = (int)cover_pool.params().div_size;
    const auto dc = chunk_size_xy / (u32)ds;
    fm_assert(q.radius <= 1u << 20);
    const auto R = (int)q.radius;
    visibility_tests X{w, q, pred};
    const auto &P = X.P, &T = X.T, &body_lo = X.body_lo, &body_hi = X.body_hi;
    const auto to_point = [&](Vector2i px) { return X.to_point(px); };

    // cell n spans px n*ds - half_tile up to the next one, so cells line up with chunk edges
    const auto cell_of = [ds](Vector2i px) {
        return Vector2i{floormat::floor_div(px.x() + half_tile<int>, ds), floormat::floor_div(px.y() + half_tile<int>, ds)};
    };
    const auto center_of = [ds](Vector2i n) { return n*ds + Vector2i{ds/2 - half_tile<int>}; };

    // Where candidate centers can lie, both ends included.
    auto cand_lo = P - Vector2i{R}, cand_hi = P + Vector2i{R};
    if (q.area)
    {
        const auto& area = *q.area;
        cand_lo = Math::max(cand_lo, P + area.min());
        cand_hi = Math::min(cand_hi, P + area.max() - Vector2i{1});
        if (!(cand_lo <= cand_hi).all())
            return {};
    }
    const auto in_area = [&](Vector2i center) {
        if (!q.area)
            return true;
        const auto& area = *q.area;
        return (center - P >= area.min()).all() && (center - P < area.max()).all();
    };

    const auto against = (float)(body_hi.max() + ds);
    // Returns false when the scan below would fill no octant and find no candidate, since every octant it reads is
    // filled and no blocker is near enough to a cell.
    const auto needs_scan = [&] {
        constexpr auto n = (int)Grid::Cover::octant_count;
        const auto tile_of = [](int px) { return floormat::floor_div(px + half_tile<int>, tile_size_xy); };
        for (auto y = tile_of(cand_lo.y()); y <= tile_of(cand_hi.y()); y++)
            for (auto x = tile_of(cand_lo.x()); x <= tile_of(cand_hi.x()); x++)
            {
                const auto nw = Vector2i{x, y}*tile_size_xy - Vector2i{half_tile<int>};
                const auto first = center_of(cell_of(nw)), last = center_of(cell_of(nw + Vector2i{tile_size_xy - 1}));
                // From this far, the bearings of a tile's cells to the threat lie between those of its corners.
                if (Math::max(first - T, T - last).max() < tile_size_xy)
                    return true;
                const auto pt = to_point(first);
                auto* c = w.at(pt.chunk3());
                if (!c)
                    continue;
                const auto g = cover_pool[*c];
                if (g.is_marked_stale())
                    return true;
                const auto k = (int)octants_around(Vector2(T - first)).lo;
                auto k_min = 0, k_max = 0;
                for (const auto corner : { Vector2i{last.x(), first.y()}, Vector2i{first.x(), last.y()}, last })
                {
                    const auto dk = ((int)octants_around(Vector2(T - corner)).lo - k + n + n/2) % n - n/2;
                    k_min = Math::min(k_min, dk);
                    k_max = Math::max(k_max, dk);
                }
                for (auto dk = k_min; dk <= k_max + 1; dk++)
                {
                    const auto octant = (u32)((k + dk + n) % n);
                    if (!(g.built_octants() & 1u << octant)
                        || (float)(g.min_distance_in_tile(pt.local(), octant)*ds) <= against)
                        return true;
                }
            }
        return false;
    };
    if (!needs_scan())
        return {};

    const auto lo = cell_of(cand_lo - body_hi), span = cell_of(cand_hi + body_hi) - lo + Vector2i{1};
    const auto count = (usize)span.x()*(usize)span.y();
    fm_assert(count <= (u32)-1);
    ScratchBuffer<u8> known;
    known.resize((u32)count);
    ScratchBuffer<cell_info> cells;
    cells.resize(NoInit, (u32)count);

    // dc is also a miss, so a threat past the cap reads as exposed
    const auto hides = [&](u16 d, float len) {
        return d != Grid::Cover::blocked && d < dc && (float)(d*(u32)ds) < len;
    };

    const auto fills0 = cover_pool.octant_fills();
    bool out_of_fills = false;
    const auto may_fill = [&] {
        out_of_fills = out_of_fills || cover_pool.octant_fills() - fills0 >= q.max_fills;
        return !out_of_fills;
    };
    // False, with g unchanged, when building g or filling octant k would pass q.max_fills.
    const auto ensure = [&](Grid::Cover::Grid& g, u32 k) {
        if (g.is_marked_stale())
        {
            if (!may_fill())
                return false;
            g.build_if_stale();
        }
        if (!(g.built_octants() & 1u << k))
        {
            if (!may_fill())
                return false;
            (void)g.ensure_octant(k);
        }
        return true;
    };

    const auto look = [&](Vector2i n) -> cell_info {
        const auto i = (u32)(n.y() - lo.y())*(u32)span.x() + (u32)(n.x() - lo.x());
        if (known[i])
            return cells[i];
        known[i] = true;
        cells[i] = { false, false, Grid::Cover::blocked };
        const auto center = center_of(n);
        const auto pt = to_point(center);
        auto* c = w.at(pt.chunk3());
        const auto v = Vector2(T - center);
        const auto len = v.length();
        if (!c || len < 1)
            return cells[i];
        auto g = cover_pool[*c];
        // The cell's center sees the threat between two octants. Either one hiding it makes a
        // candidate, since the slope check below decides exactly.
        const auto k = octants_around(v);
        if (!ensure(g, k.lo) || !ensure(g, k.hi))
        {
            known[i] = false;
            return cells[i];
        }
        const auto cell = g.get_cell_index_from_coord(pt.intra());
        const auto d0 = g.distance(cell, k.lo), d1 = g.distance(cell, k.hi);
        const auto d = hides(d0, len) && hides(d1, len) ? Math::min(d0, d1) : hides(d1, len) ? d1 : d0;
        cells[i] = { hides(d, len), d == Grid::Cover::blocked, d };
        return cells[i];
    };

    // Octant k's distance at cell n, empty when n's chunk doesn't exist or filling k would pass q.max_fills.
    // Cells under a body near a chunk edge lie in the next chunk, whose octants are filled lazily too.
    const auto distance_at = [&](Vector2i n, u32 k) -> Optional<u16> {
        const auto pt = to_point(center_of(n));
        auto* c = w.at(pt.chunk3());
        if (!c)
            return {};
        auto g = cover_pool[*c];
        if (!ensure(g, k))
            return {};
        return g.distance(g.get_cell_index_from_coord(pt.intra()), k);
    };

    const auto cells_under = [&](Vector2i center) {
        return cell_span{cell_of(center - body_lo), cell_of(center + body_hi - Vector2i{1})};
    };

    const auto is_passable = [&](Vector2i center) { return X.is_passable(center); };

    // A body flush against a blocker covers cells the blocker clears. The slope check covers those.
    const auto body_hidden = [&](Vector2i center) {
        const auto [a, b] = cells_under(center);
        for (auto y = a.y(); y <= b.y(); y++)
            for (auto x = a.x(); x <= b.x(); x++)
                if (const auto info = look({x, y}); !info.hidden && !info.blocked)
                    return false;
        return true;
    };

    // True when, in each of the q.octants octants centered on the one nearest the bearing to the
    // threat, the highest distance among the cells under a body at center passes hides() at the
    // distance to the threat. False when a cell's chunk doesn't exist, as look() reads it as seen.
    const auto half = (int)(q.octants/2u);
    const auto hidden_in_octants = [&](Vector2i center) {
        constexpr auto n = (int)Grid::Cover::octant_count;
        const auto v = Vector2(T - center);
        const auto len = v.length();
        const auto m = (int)nearest_octant(v);
        const auto [a, b] = cells_under(center);
        for (auto j = -half; j <= half; j++)
        {
            const auto k = (u32)((m + j + n) % n);
            // Stays 0, which hides, when every cell is blocked.
            u16 highest = 0;
            for (auto y = a.y(); y <= b.y(); y++)
                for (auto x = a.x(); x <= b.x(); x++)
                {
                    const auto d = distance_at({x, y}, k);
                    if (!d)
                        return false;
                    if (*d != Grid::Cover::blocked)
                        highest = Math::max(highest, *d);
                }
            if (!hides(highest, len))
                return false;
        }
        return true;
    };

    ScratchBuffer<candidate> cands;
    for (auto y = lo.y(); y < lo.y() + span.y(); y++)
        for (auto x = lo.x(); x < lo.x() + span.x(); x++)
        {
            const auto center = center_of({x, y});
            const auto off = center - P;
            if (point::distance_squared(off) > (u64)R*(u64)R || !in_area(center))
                continue;
            // With q.octants, look() still reads the center's two bracketing octants, for blocker_px.
            // Its hidden is then also implied by hidden_in_octants(), unless the center is blocked.
            const auto info = look({x, y});
            const auto blocker_px = info.distance*(u32)ds;
            const auto ok = info.hidden && (float)blocker_px <= against && is_passable(center)
                            && (q.octants ? hidden_in_octants(center) : body_hidden(center));
            if (out_of_fills)
            {
                result ret;
                ret.fills = cover_pool.octant_fills() - fills0;
                ret.out_of_fills = true;
                return ret;
            }
            if (!ok)
                continue;
            const auto a = Math::abs(off);
            const auto walk_dist = (float)Math::max(a.x(), a.y()) + (Math::sqrt(2.f) - 1) * (float)Math::min(a.x(), a.y());
            cands.push_back({center, walk_dist, blocker_px});
        }
    // Cells mirrored about the npc's row or column can tie on both keys. std::sort leaves the
    // order of equal elements to the standard library, so the position breaks the tie and every
    // library picks the same cell.
    std::sort(cands.begin(), cands.end(), [](const candidate& a, const candidate& b) {
        if (a.walk_dist != b.walk_dist)
            return a.walk_dist < b.walk_dist;
        if (a.blocker_px != b.blocker_px)
            return a.blocker_px < b.blocker_px;
        return a.center.y() != b.center.y() ? a.center.y() < b.center.y() : a.center.x() < b.center.x();
    });

    result ret;
    ret.candidates = cands.size();
    ret.fills = cover_pool.octant_fills() - fills0;
    if (cands.empty())
        return ret;

    const auto min_size = (int)Math::min(q.body_size.x(), q.body_size.y());
    const auto step_px = X.step_px;
    const auto max_push = (int)Math::ceil(against * Math::sqrt(2.f)) + min_size;
    // The candidate nearest a spot may be filtered out, so a shift reaches two cells.
    const auto range = 2*ds;

    ScratchBuffer<Range2Di> rects;
    {
        // place() pushes a body up to max_push px toward the threat. One pushed past it is never hidden.
        const auto lo = cand_lo - Vector2i{range + 1}, hi = cand_hi + Vector2i{range + 1};
        X.collect_rects_between_threat_and_bodies(Math::min(lo, Math::max(T, lo - Vector2i{max_push})),
                                                  Math::max(hi, Math::min(T, hi + Vector2i{max_push})), rects);
    }

    const auto shift_to_cover = [&](const square_box& body) -> Optional<int> {
        Optional<int> best;
        for (const auto& run : X.runs)
        {
            auto t_lo = (i64)-range, t_hi = (i64)range;
            for (const auto a : { body.a0, body.a1 })
                for (const auto d : { body.d0, body.d1 })
                {
                    // run.lo < (a + 2t)/d < run.hi
                    t_lo = Math::max(t_lo, floor_div(run.lo.a*d - a*run.lo.d, 2*run.lo.d) + 1);
                    t_hi = Math::min(t_hi, -floor_div(a*run.hi.d - run.hi.a*d, 2*run.hi.d) - 1);
                }
            if (t_lo > t_hi)
                continue;
            const auto t = (int)(t_lo > 0 ? t_lo : t_hi < 0 ? t_hi : 0);
            if (!best || Math::abs(t) < Math::abs(*best))
                best = t;
        }
        return best;
    };

    const auto place = [&](Vector2i start, Vector2i axis) -> Optional<Vector2i> {
        if (!is_passable(start))
            return {};
        // A blocker stops the body over at least the body's size along the axis, so steps of half
        // of it can't skip one.
        int lo_px = 0, hi_px = -1;
        for (auto p = step_px; p < max_push + step_px && hi_px < 0; p += step_px)
        {
            const auto pp = Math::min(p, max_push);
            if (is_passable(start + axis*pp))
                lo_px = pp;
            else
                hi_px = pp;
        }
        if (hi_px < 0)
            return {};
        while (hi_px - lo_px > 1)
        {
            const auto mid = (lo_px + hi_px) / 2;
            if (is_passable(start + axis*mid))
                lo_px = mid;
            else
                hi_px = mid;
        }
        return start + axis*lo_px;
    };

    ScratchBuffer<tested_position> tested_positions;
    for (const auto& cand : cands)
    {
        const auto axis = axis_toward(T - cand.center);
        const auto across = across_of(axis);
        auto p = place(cand.center, axis);
        if (!p)
            continue;
        // Candidates in line with each other along axis end up at the same position.
        auto j = 0u;
        while (j < tested_positions.size() && (tested_positions[j].pos != *p || tested_positions[j].axis != axis))
            j++;
        if (j < tested_positions.size())
        {
            if (!ret.found && !tested_positions[j].is_hidden)
                ret.rejected++;
            continue;
        }
        auto body = X.body_at(*p, axis, across, T);
        X.build_runs(T, body, range, axis, across, rects);
        auto seen = !X.is_hidden(body);
        const auto is_hidden_unshifted = !seen;
        if (seen)
        {
            if (const auto t = shift_to_cover(body))
                if (const auto x = place(cand.center + across * *t, axis))
                {
                    p = x;
                    body = X.body_at(*p, axis, across, T);
                    X.build_runs(T, body, 0, axis, across, rects);
                }
            seen = !X.is_hidden(body);
        }
        seen = seen || !X.is_hidden_from_threat_in_neighbor_octants(*p, axis, rects);
        if (is_hidden_unshifted)
            tested_positions.push_back({*p, axis, !seen});
        if (seen)
        {
            if (!ret.found)
                ret.rejected++;
            continue;
        }
        if (q.max_cover_end_dist)
            p = X.move_spot_to_cover_end(*p, axis, across);
        const auto pt = to_point(*p);
        if (!ret.found)
        {
            ret.pos = pt;
            ret.axis = axis;
            ret.found = true;
        }
        if (!list_spots)
            break;
        auto i = 0u;
        while (i < spots.size() && spots[i].pos != pt)
            i++;
        if (i == spots.size())
            arrayAppend(spots, spot{pt, axis});
    }
    if (list_spots)
        ret.spots = spots;
    return ret;
}

bool finder::is_hidden_at(world& w, point threat, const spot& s, Vector2ui body_size)
{
    return body_checker{w, s.pos, body_size, {&threat, 1}}.is_hidden_from(threat, s.axis);
}

bool finder::is_hidden_from_threat_in_neighbor_octants(world& w, point threat, const spot& s, Vector2ui body_size,
                                                       u8 octants)
{
    fm_assert(s.pos.chunk3().z == threat.chunk3().z);
    visibility_tests X{w, {s.pos, body_size, threat, 0, octants}, Search::never_continue};
    ScratchBuffer<Range2Di> rects;
    X.collect_rects_between_threat_and_bodies(X.P, X.P, rects);
    return X.is_hidden_from_threat_in_neighbor_octants(X.P, s.axis, rects);
}

point finder::move_to_cover_end(world& w, const query& q, Vector2i axis, const Search::pred& pred,
                               ArrayView<const point> also_from)
{
    fm_assert(q.pos.chunk3().z == q.threat.chunk3().z);
    visibility_tests X{w, q, pred};
    const auto across = across_of(axis);
    const auto end = X.move_spot_to_cover_end(X.P, axis, across);
    if (end == X.P || also_from.isEmpty())
        return X.to_point(end);
    // Every segment from an also_from point to a body on the stretch lies in this box.
    auto lo = Math::min(X.P, end) - X.ext_lo, hi = Math::max(X.P, end) + X.ext_hi;
    for (const auto& pt : also_from)
    {
        lo = Math::min(lo, Vector3i(pt).xy());
        hi = Math::max(hi, Vector3i(pt).xy());
    }
    ScratchBuffer<Range2Di> rects;
    X.collect_rects(lo - Vector2i{1}, hi + Vector2i{1}, rects);
    const auto is_hidden_from_all = [&](Vector2i pos) {
        for (const auto& pt : also_from)
            if (!X.is_hidden_by(Vector3i(pt).xy(), pos, axis, rects))
                return false;
        return true;
    };
    if (is_hidden_from_all(end))
        return X.to_point(end);
    // Assumes the stretch nearer q.pos stays hidden, as the move does.
    const auto len = Math::abs(end.x() - X.P.x()) + Math::abs(end.y() - X.P.y());
    const auto dir = (end - X.P)/len;
    auto a = 0, b = len;
    while (b - a > 1)
    {
        const auto mid = (a + b)/2;
        const auto pos = X.P + dir*mid;
        if (X.end_test(pos, axis, across) == end_step::hidden && is_hidden_from_all(pos))
            a = mid;
        else
            b = mid;
    }
    return X.to_point(X.P + dir*a);
}

body_checker::body_checker(world& w, point pos, Vector2ui body_size, ArrayView<const point> threats) :
    _w{w}, _pos{pos}, _body_size{body_size}
{
    const visibility_tests X{w, {pos, body_size, pos, 0}, Search::never_continue};
    auto lo = X.P - X.ext_lo, hi = X.P + X.ext_hi;
    for (const auto& pt : threats)
    {
        lo = Math::min(lo, Vector3i(pt).xy());
        hi = Math::max(hi, Vector3i(pt).xy());
    }
    X.collect_rects(lo - Vector2i{1}, hi + Vector2i{1}, _rects);
}

body_checker::~body_checker() noexcept = default;

bool body_checker::is_hidden_from(point threat, Vector2i axis)
{
    fm_assert(_pos.chunk3().z == threat.chunk3().z);
    visibility_tests X{_w, {_pos, _body_size, threat, 0}, Search::never_continue};
    return X.is_hidden_by(X.T, X.P, axis, _rects);
}

} // namespace floormat::Cover::Point
