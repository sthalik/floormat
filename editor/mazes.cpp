#include "mazes.hpp"
#include "src/world.hpp"
#include "src/tile-image.hpp"
#include "src/ground-atlas.hpp"
#include "src/grid-pass.hpp"
#include "src/search-octile.hpp"
#include "src/point.inl"
#include "src/intra-coord.inl"
#include "src/object.hpp"
#include "src/object-storage.inl"
#include "src/scenery.hpp"
#include "src/critter.hpp"
#include "src/light.hpp"
#include "src/hole.hpp"
#include "loader/loader.hpp"
#include "compat/any-of.hpp"
#include "compat/assert.hpp"
#include "compat/count-if.hpp"
#include "compat/function-view.hpp"
#include "compat/floor-divmod.hpp"
#include <utility>
#include <cr/GrowableArray.h>
#include <cr/StructuredBindings.h>
#include <mg/Functions.h>
#include <mg/Range.h>

namespace floormat::mazes {

namespace {

constexpr inline u32 maze_pitch = 2, room_min = 4, room_spread = 5;

enum : u8 { open_e = 1 << 0, open_s = 1 << 1 };
enum : u8 { wall_w = 1 << 0, wall_n = 1 << 1 };

struct rng
{
    u64 s;

    // splitmix64, then Lemire's multiply-shift onto [0, n)
    u32 operator()(u32 n)
    {
        s += 0x9e3779b97f4a7c15u;
        auto z = s;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
        z ^= z >> 31;
        return (u32)(((z >> 32) * n) >> 32);
    }
};

struct cell_graph
{
    struct adjacent { u32 cell[4]; u32 count; };

    u32 w, h;
    Array<u8> flags;

    cell_graph(u32 w, u32 h): w{w}, h{h}, flags{ValueInit, w*h} {}

    adjacent neighbors(u32 c) const
    {
        adjacent r{};
        const auto x = c % w, y = c / w;
        if (x > 0)
            r.cell[r.count++] = c - 1;
        if (x + 1 < w)
            r.cell[r.count++] = c + 1;
        if (y > 0)
            r.cell[r.count++] = c - w;
        if (y + 1 < h)
            r.cell[r.count++] = c + w;
        return r;
    }

    // one bit per wall, kept on the west or north cell of the pair
    bool is_open(u32 a, u32 b) const
    {
        const auto [lo, hi] = Math::minmax(a, b);
        return (flags[lo] & (hi == lo + 1 ? open_e : open_s)) != 0;
    }

    void connect(u32 a, u32 b)
    {
        const auto [lo, hi] = Math::minmax(a, b);
        flags[lo] |= hi == lo + 1 ? open_e : open_s;
    }

    u32 degree(u32 c) const
    {
        const auto nb = neighbors(c);
        return count_if(ArrayView<const u32>{nb.cell, nb.count}, [&](u32 x) { return is_open(c, x); });
    }
};

void wilson(cell_graph& g, rng& r)
{
    const auto n = g.w*g.h;
    Array<u8> in_tree{ValueInit, n};
    Array<u32> next{NoInit, n};
    in_tree[0] = 1;
    for (u32 s = 0; s < n; s++)
    {
        // a revisit overwrites next[], which erases the loop
        for (auto c = s; !in_tree[c]; c = next[c])
        {
            const auto nb = g.neighbors(c);
            next[c] = nb.cell[r(nb.count)];
        }
        for (auto c = s; !in_tree[c]; c = next[c])
        {
            in_tree[c] = 1;
            g.connect(c, next[c]);
        }
    }
}

void prim(cell_graph& g, rng& r)
{
    enum : u8 { unseen, queued, seen };
    const auto n = g.w*g.h;
    Array<u8> state{ValueInit, n};
    Array<u32> frontier{NoInit, n};
    u32 top = 0;

    const auto visit = [&](u32 c) {
        state[c] = seen;
        const auto nb = g.neighbors(c);
        for (auto i = 0u; i < nb.count; i++)
            if (state[nb.cell[i]] == unseen)
            {
                state[nb.cell[i]] = queued;
                frontier[top++] = nb.cell[i];
            }
    };

    visit(0);
    while (top > 0)
    {
        const auto i = r(top);
        const auto c = frontier[i];
        frontier[i] = frontier[--top];
        const auto nb = g.neighbors(c);
        u32 cand[4], k = 0;
        for (auto j = 0u; j < nb.count; j++)
            if (state[nb.cell[j]] == seen)
                cand[k++] = nb.cell[j];
        g.connect(c, cand[r(k)]);
        visit(c);
    }
}

// The newest cell 3 times in 4. Always the newest (randomized_dfs()) has longer routes,
// but leaves long dead ends near the exit, which f >= C* keeps A* out of.
void growing_tree(cell_graph& g, rng& r)
{
    const auto n = g.w*g.h;
    Array<u8> seen{ValueInit, n};
    Array<u32> active{NoInit, n};
    u32 top = 0;
    const auto start = r(n);
    seen[start] = 1;
    active[top++] = start;
    while (top > 0)
    {
        const auto i = r(4) ? top - 1 : r(top);
        const auto c = active[i];
        const auto nb = g.neighbors(c);
        u32 cand[4], k = 0;
        for (auto j = 0u; j < nb.count; j++)
            if (!seen[nb.cell[j]])
                cand[k++] = nb.cell[j];
        if (k == 0)
        {
            active[i] = active[--top];
            continue;
        }
        const auto d = cand[r(k)];
        g.connect(c, d);
        seen[d] = 1;
        active[top++] = d;
    }
}

void randomized_dfs(cell_graph& g, rng& r)
{
    const auto n = g.w*g.h;
    Array<u8> seen{ValueInit, n};
    Array<u32> stack{NoInit, n};
    u32 top = 0;
    const auto start = r(n);
    seen[start] = 1;
    stack[top++] = start;
    while (top > 0)
    {
        const auto c = stack[top - 1];
        const auto nb = g.neighbors(c);
        u32 cand[4], k = 0;
        for (auto j = 0u; j < nb.count; j++)
            if (!seen[nb.cell[j]])
                cand[k++] = nb.cell[j];
        if (k == 0)
        {
            top--;
            continue;
        }
        const auto d = cand[r(k)];
        g.connect(c, d);
        seen[d] = 1;
        stack[top++] = d;
    }
}

void braid(cell_graph& g, rng& r)
{
    const auto n = g.w*g.h;
    Array<u32> order{NoInit, n};
    for (u32 i = 0; i < n; i++)
        order[i] = i;
    for (auto i = n - 1; i > 0; i--)
        std::swap(order[i], order[r(i + 1)]);

    for (auto c : order)
    {
        if (g.degree(c) != 1)
            continue;
        const auto nb = g.neighbors(c);
        u32 closed[4], dead[4], nc = 0, nd = 0;
        for (auto k = 0u; k < nb.count; k++)
            if (!g.is_open(c, nb.cell[k]))
            {
                closed[nc++] = nb.cell[k];
                if (g.degree(nb.cell[k]) == 1)
                    dead[nd++] = nb.cell[k];
            }
        g.connect(c, nd ? dead[r(nd)] : closed[r(nc)]);
    }
}

// Tiles [0, size]² so that the last row and column carry the east and south seal.
struct wall_map
{
    u32 size;
    Array<u8> walls;

    explicit wall_map(u32 size): size{size}, walls{ValueInit, (size+1)*(size+1)} {}
    u8& at(u32 x, u32 y) { return walls[y*(size+1) + x]; }
    u8 at(u32 x, u32 y) const { return walls[y*(size+1) + x]; }
};

wall_map draw_maze(const cell_graph& g)
{
    const auto size = g.w*maze_pitch;
    wall_map m{size};
    for (u32 y = 0; y <= size; y++)
        for (u32 x = 0; x <= size; x++)
        {
            const auto cx = x / maze_pitch, cy = y / maze_pitch;
            if (x % maze_pitch == 0 && y < size)
                if (x == 0 || x == size || !g.is_open(cy*g.w + cx - 1, cy*g.w + cx))
                    m.at(x, y) |= wall_w;
            if (y % maze_pitch == 0 && x < size)
                if (y == 0 || y == size || !g.is_open((cy-1)*g.w + cx, cy*g.w + cx))
                    m.at(x, y) |= wall_n;
        }
    return m;
}

Array<u32> room_lines(rng& r)
{
    Array<u32> lines;
    arrayReserve(lines, map_tiles/room_min + 1);
    arrayAppend(lines, 0u);
    for (;;)
    {
        const auto x = lines.back() + room_min + r(room_spread);
        if (x + room_min > map_tiles)
            break;
        arrayAppend(lines, x);
    }
    arrayAppend(lines, map_tiles);
    return lines;
}

wall_map draw_rooms(rng& r)
{
    const auto xs = room_lines(r), ys = room_lines(r);
    cell_graph g{(u32)xs.size() - 1, (u32)ys.size() - 1};
    wilson(g, r);
    // The spanning tree opens about half the walls. Opening half of the rest leaves doors in 75 %.
    for (u32 c = 0; c < g.w*g.h; c++)
    {
        if (c % g.w + 1 < g.w && r(2))
            g.connect(c, c + 1);
        if (c / g.w + 1 < g.h && r(2))
            g.connect(c, c + g.w);
    }

    wall_map m{map_tiles};
    for (u32 j = 0; j < g.h; j++)
        for (u32 i = 0; i <= g.w; i++)
        {
            const auto y0 = ys[j], len = ys[j+1] - y0;
            const bool door = i > 0 && i < g.w && g.is_open(j*g.w + i - 1, j*g.w + i);
            const auto door_y = door ? y0 + 1 + r(len - 2) : (u32)-1;
            for (auto y = y0; y < y0 + len; y++)
                if (y != door_y)
                    m.at(xs[i], y) |= wall_w;
        }
    for (u32 j = 0; j <= g.h; j++)
        for (u32 i = 0; i < g.w; i++)
        {
            const auto x0 = xs[i], len = xs[i+1] - x0;
            const bool door = j > 0 && j < g.h && g.is_open((j-1)*g.w + i, j*g.w + i);
            const auto door_x = door ? x0 + 1 + r(len - 2) : (u32)-1;
            for (auto x = x0; x < x0 + len; x++)
                if (x != door_x)
                    m.at(x, ys[j]) |= wall_n;
        }
    return m;
}

struct far_tile { u32 tile, dist; };

far_tile farthest(const wall_map& m, u32 src)
{
    const auto n = m.size;
    Array<u32> dist{DirectInit, n*n, (u32)-1};
    Array<u32> queue{NoInit, n*n};
    u32 head = 0, tail = 0;
    dist[src] = 0;
    queue[tail++] = src;
    far_tile best{src, 0};

    while (head < tail)
    {
        const auto t = queue[head++];
        const auto x = t % n, y = t / n;
        if (dist[t] > best.dist)
            best = {t, dist[t]};
        const auto visit = [&](u32 u) {
            if (dist[u] != (u32)-1)
                return;
            dist[u] = dist[t] + 1;
            queue[tail++] = u;
        };
        if (x + 1 < n && !(m.at(x+1, y) & wall_w))
            visit(t + 1);
        if (x > 0 && !(m.at(x, y) & wall_w))
            visit(t - 1);
        if (y + 1 < n && !(m.at(x, y+1) & wall_n))
            visit(t + n);
        if (y > 0 && !(m.at(x, y) & wall_n))
            visit(t - n);
    }
    return best;
}

point tile_point(chunk_coords_ origin, const wall_map& m, u32 t)
{
    return { global_coords{origin, {}} + Vector2i{(int)(t % m.size), (int)(t / m.size)}, {} };
}

point cell_center(point origin, Vector2i cell)
{
    constexpr auto pitch = (int)maze_pitch;
    return point::normalize_coords(origin, cell*pitch*tile_size_xy + Vector2i{pitch*tile_size_xy/2 - half_tile<int>});
}

void draw_map(world& w, chunk_coords_ origin, const wall_map& m, i16 chunks, const wall_image_proto& wall)
{
    const auto ground = loader.ground_atlas("floor-tiles");
    for (i16 cy = 0; cy < chunks; cy++)
        for (i16 cx = 0; cx < chunks; cx++)
        {
            auto& c = w[chunk_coords_{(i16)(origin.x + cx), (i16)(origin.y + cy), 0}];
            for (u8 ly = 0; ly < TILE_MAX_DIM; ly++)
                for (u8 lx = 0; lx < TILE_MAX_DIM; lx++)
                {
                    const auto pos = local_coords{lx, ly};
                    c.set_ground(pos, { ground, variant_t((lx + ly) % ground->num_tiles()) });
                    const auto x = (u32)cx*TILE_MAX_DIM + lx, y = (u32)cy*TILE_MAX_DIM + ly;
                    if (x > m.size || y > m.size)
                        continue;
                    const auto bits = m.at(x, y);
                    if (bits & wall_w)
                        c.set_wall_west(pos, wall);
                    if (bits & wall_n)
                        c.set_wall_north(pos, wall);
                }
            c.mark_modified();
            c.ensure_passability();
        }
}

wall_map make_map(kind k, rng& r)
{
    if (k == kind::rooms)
        return draw_rooms(r);
    cell_graph g{map_tiles/maze_pitch, map_tiles/maze_pitch};
    if (k == kind::braid)
    {
        wilson(g, r);
        braid(g, r);
    }
    else
        prim(g, r);
    return draw_maze(g);
}

// Returns the node of the first candidate's cell with its bit set. Dijkstra needs the box free at from and to.
point open_point(world& w, Grid::Pass::Pool& pool, point centre)
{
    constexpr Vector2i offsets[] = { {0, 0}, {-8, -8}, {-8, 0}, {0, -8}, {-16, -16}, {8, 8}, };
    const auto d = (i32)pool.params().div_size(), o = (i32)pool.params().node_offset();
    for (auto off : offsets)
    {
        const auto pt = point::normalize_coords(centre, off);
        auto g = pool[w[pt.chunk3()]];
        g.build_if_stale();
        const auto ip = Vector2i(intra_coord{pt});
        if (g.bit(g.get_bitmask_index_from_coord(intra_coord{pt})))
            return point::normalize_coords(pt, Vector2i{o - (ip.x() & (d - 1)), o - (ip.y() & (d - 1))});
    }
    fm_abort("no open pass cell near the tile centre");
}

enum class side : u8 { w, e, n, s };

struct opening
{
    u32 cell;
    side s;
    Vector2i outside;
};

struct cell_bfs
{
    const cell_graph& g;
    Array<u32> dist, queue;

    explicit cell_bfs(const cell_graph& g): g{g}, dist{NoInit, g.w*g.h}, queue{NoInit, g.w*g.h} {}

    void run(u32 src)
    {
        for (auto& d : dist)
            d = (u32)-1;
        u32 head = 0, tail = 0;
        dist[src] = 0;
        queue[tail++] = src;
        while (head < tail)
        {
            const auto c = queue[head++];
            const auto nb = g.neighbors(c);
            for (auto i = 0u; i < nb.count; i++)
                if (const auto u = nb.cell[i]; dist[u] == (u32)-1 && g.is_open(c, u))
                {
                    dist[u] = dist[c] + 1;
                    queue[tail++] = u;
                }
        }
    }
};

struct maze_endpoints
{
    u32 entrance;
    opening exit;
    u32 dist;
};

// A* with a consistent h expands every node with g + h < C*. Picks the border entrance and exit
// with the most cells under that bound, counted at cell resolution.
maze_endpoints pick_endpoints(const cell_graph& g, Search::octile oct)
{
    constexpr auto cell_px = maze_pitch*(u32)tile_size_xy;
    const auto n = g.w*g.h;
    Array<opening> exits;
    arrayReserve(exits, 2*(g.w + g.h));
    for (u32 x = 0; x < g.w; x++)
    {
        arrayAppend(exits, opening{x, side::n, {(int)x, -1}});
        arrayAppend(exits, opening{(g.h-1)*g.w + x, side::s, {(int)x, (int)g.h}});
    }
    for (u32 y = 0; y < g.h; y++)
    {
        arrayAppend(exits, opening{y*g.w, side::w, {-1, (int)y}});
        arrayAppend(exits, opening{y*g.w + g.w-1, side::e, {(int)g.w, (int)y}});
    }

    cell_bfs bfs{g};
    // A cell under the bound is at most as far from the entrance as the exit cell, so the count
    // of those caps the exit's score and skips the full count for most exits.
    Array<u32> at_most{NoInit, n};
    maze_endpoints best{};
    u32 best_count = 0;
    for (u32 s = 0; s < n; s++)
    {
        const auto sx = s % g.w, sy = s / g.w;
        if (sx != 0 && sy != 0 && sx != g.w-1 && sy != g.h-1)
            continue;
        bfs.run(s);
        for (auto& k : at_most)
            k = 0;
        for (auto d : bfs.dist)
            at_most[d]++;
        for (auto k = 1u; k < n; k++)
            at_most[k] += at_most[k-1];

        for (const auto& e : exits)
        {
            const auto de = bfs.dist[e.cell];
            if (e.cell == s || at_most[de] < best_count)
                continue;
            const auto C = (de + 1)*cell_px;
            u32 count = 0;
            for (u32 y = 0, c = 0; y < g.h; y++)
                for (u32 x = 0; x < g.w; x++, c++)
                {
                    const auto delta = (Vector2i{(int)x, (int)y} - e.outside)*(int)cell_px;
                    count += bfs.dist[c]*cell_px + oct(delta) < C;
                }
            if (count > best_count || (count == best_count && de > best.dist))
            {
                best_count = count;
                best = {s, e, de};
            }
        }
    }
    return best;
}

struct labyrinth_endpoints { u32 entrance, exit, cells; };

// Returns two rows of the west column with the longest route of at most max_cells. It runs from the cell
// west of `exit` along the ring to the cell west of `entrance`, then through the labyrinth to `exit`.
labyrinth_endpoints pick_west_endpoints(const cell_graph& g, u32 max_cells)
{
    cell_bfs bfs{g};
    labyrinth_endpoints best{};
    for (u32 e = 0; e < g.h; e++)
    {
        bfs.run(e*g.w);
        for (u32 t = 0; t < g.h; t++)
        {
            const auto cells = (e > t ? e - t : t - e) + 1 + bfs.dist[t*g.w];
            if (t != e && cells <= max_cells && cells > best.cells)
                best = {e, t, cells};
        }
    }
    return best;
}

} // namespace

StringView name(kind k)
{
    switch (k)
    {
    case kind::rooms: return "rooms"_s;
    case kind::braid: return "braid"_s;
    case kind::prim: return "prim"_s;
    case kind::COUNT: break;
    }
    fm_abort("mazes: bad kind %d", (int)k);
}

route build(world& w, kind k, chunk_coords_ origin, Grid::Pass::Pool& pool)
{
    fm_assert(origin.z == 0);
    fm_assert(pool.params().bbox_size == bbox_size);
    auto r = rng{0x5eed0000u + (u32)k};
    const auto m = make_map(k, r);
    draw_map(w, origin, m, map_chunks, wall_image_proto{loader.wall_atlas("empty", loader_policy::warn), 0});

    const auto a = farthest(m, 0), b = farthest(m, a.tile);
    const auto from = open_point(w, pool, tile_point(origin, m, a.tile));
    const auto to = open_point(w, pool, tile_point(origin, m, b.tile));

    const auto oct = Search::octile{pool.params().div_size()};
    const auto h_max = oct(tile_point(origin, m, 0), tile_point(origin, m, m.size*m.size - 1)) + 2*tile_size_xy;
    // If the walk through the BFS path's tile centres is passable, the optimum costs at most
    // b.dist*tile_size_xy. A pushed node's g is then at most that plus one step and its h at most
    // h_max, so this max_dist prunes nothing. A larger one only grows Search::cache's rectangle.
    const auto max_dist = b.dist*tile_size_xy + h_max + 2*tile_size_xy;
    return { from, to, max_dist, b.dist };
}

route replace(world& w, chunk_coords_ origin, u32 cells, u64 seed,
              Grid::Pass::Pool& pool, object_id keep)
{
    fm_assert(cells >= 2);
    constexpr auto pitch = (int)maze_pitch;
    auto r = rng{seed};
    cell_graph g{cells, cells};
    growing_tree(g, r);
    const auto oct = Search::octile{pool.params().div_size()};
    const auto endpoints = pick_endpoints(g, oct);
    const auto& ex = endpoints.exit;
    auto m = draw_maze(g);
    {
        const auto x0 = (ex.cell % g.w)*maze_pitch, y0 = (ex.cell / g.w)*maze_pitch;
        for (auto k = 0u; k < maze_pitch; k++)
            switch (ex.s)
            {
            case side::w: m.at(0, y0 + k) &= (u8)~wall_w; break;
            case side::e: m.at(m.size, y0 + k) &= (u8)~wall_w; break;
            case side::n: m.at(x0 + k, 0) &= (u8)~wall_n; break;
            case side::s: m.at(x0 + k, m.size) &= (u8)~wall_n; break;
            }
    }

    const Range2Di maze_rect{{}, Vector2i{(int)m.size + 1}};
    const auto square = Range2Di::fromSize(ex.outside*pitch, Vector2i{pitch});
    const auto tiles = Math::join(maze_rect, square);
    const auto origin_pt = point{origin, local_coords{}, {}};
    const auto c0 = floor_divmod<TILE_MAX_DIM>(tiles.min()).first();
    const auto c1 = floor_divmod<TILE_MAX_DIM>(tiles.max() - Vector2i{1}).first();
    const auto chunk_at = [&](int cx, int cy) {
        return chunk_coords_{(i16)(origin.x + cx), (i16)(origin.y + cy), origin.z};
    };

    {
        const auto to_px = [](Range2Di t) {
            return t.scaled(tile_size<Vector2i>).translated(-half_tile<Vector2i>);
        };
        const Range2Di rects[] = { to_px(maze_rect), to_px(square) };
        const auto in_footprint = [&](const object& o) {
            const auto pos = o.position() - origin_pt;
            const auto bb = Range2Di::fromSize(pos + Vector2i{o.bbox_offset} - Vector2i{o.bbox_size}/2,
                                               Vector2i{o.bbox_size});
            return any_of(rects, [&](const Range2Di& px) { return px.contains(pos) || Math::intersects(px, bb); });
        };
        // One chunk further out for bboxes reaching in from a neighbour.
        for (auto cy = c0.y() - 1; cy <= c1.y() + 1; cy++)
            for (auto cx = c0.x() - 1; cx <= c1.x() + 1; cx++)
                if (auto* c = w.at(chunk_at(cx, cy)))
                    // Backwards because arrayRemove() shifts the tail down.
                    c->objects().visit_lists([&]<typename T>(object_list<T>& l) {
                        for (auto i = l.size(); i-- > 0; )
                            if (const object& o = l[i]; o.id != keep && in_footprint(o))
                                c->kill_object(o, i);
                    });
    }

    const auto ground = loader.ground_atlas("floor-tiles");
    const auto wall = wall_image_proto{loader.wall_atlas("concrete1", loader_policy::warn), 0};
    for (auto cy = c0.y(); cy <= c1.y(); cy++)
        for (auto cx = c0.x(); cx <= c1.x(); cx++)
        {
            const auto base = Vector2i{cx, cy}*(int)TILE_MAX_DIM;
            const auto chunk_rect = Range2Di::fromSize(base, Vector2i{(int)TILE_MAX_DIM});
            if (!Math::intersects(chunk_rect, maze_rect) && !Math::intersects(chunk_rect, square))
                continue;
            auto& c = w[chunk_at(cx, cy)];
            for (u8 ly = 0; ly < TILE_MAX_DIM; ly++)
                for (u8 lx = 0; lx < TILE_MAX_DIM; lx++)
                {
                    const auto t = base + Vector2i{lx, ly};
                    const bool in_maze = maze_rect.contains(t);
                    if (!in_maze && !square.contains(t))
                        continue;
                    const auto pos = local_coords{lx, ly};
                    c.set_ground(pos, { ground, variant_t((lx + ly) % ground->num_tiles()) });
                    c.set_wall_north(pos, {});
                    c.set_wall_west(pos, {});
                    if (!in_maze)
                        continue;
                    const auto bits = m.at((u32)t.x(), (u32)t.y());
                    if (bits & wall_w)
                        c.set_wall_west(pos, wall);
                    if (bits & wall_n)
                        c.set_wall_north(pos, wall);
                }
            c.mark_modified();
            c.ensure_passability();
        }

    const auto entrance = Vector2i{(int)(endpoints.entrance % g.w), (int)(endpoints.entrance / g.w)};
    const auto from = open_point(w, pool, cell_center(origin_pt, entrance));
    const auto to = open_point(w, pool, cell_center(origin_pt, ex.outside));

    // Same bound as build(), over the footprint's diagonal.
    const auto route_tiles = (endpoints.dist + 1)*maze_pitch;
    const auto h_max = oct(Vector2i{(int)m.size + 1 + 2*pitch}*tile_size_xy) + 2*tile_size_xy;
    const auto max_dist = route_tiles*tile_size_xy + h_max + 2*tile_size_xy;
    return { from, to, max_dist, route_tiles };
}

route build_long_route(world& w, long_route_outside outside, long_route_entrance entrance, chunk_coords_ origin,
                       u32 max_dist, u64 seed, Grid::Pass::Pool& pool)
{
    constexpr auto cell_px = maze_pitch*(u32)tile_size_xy;
    fm_assert(origin.z == 0);
    fm_assert(pool.params().bbox_size == bbox_size);
    fm_assert(max_dist >= 16*cell_px);
    auto r = rng{seed};

    // Every node lies within max_dist/2 + 1 px per axis of the midpoint of `from` and `to`, near the centre.
    const auto n = (max_dist/cell_px + 4) & ~1u, mid = n/2, max_side = mid - 2;
    const auto max_cells = (max_dist - 2*tile_size_xy)/cell_px;
    auto side = Math::min((u32)Math::ceil(Math::sqrt(4.*max_cells)), max_side);
    auto lab = cell_graph{side, side};
    labyrinth_endpoints endpoints{};
    for (;;)
    {
        randomized_dfs(lab, r);
        endpoints = pick_west_endpoints(lab, max_cells);
        if (endpoints.cells*10 >= max_cells*9 || side == max_side)
            break;
        side = Math::min(Math::max(side + 1, side*5/4), max_side);
        lab = cell_graph{side, side};
    }
    fm_assert(endpoints.cells > 0);

    cell_graph g{n, n};
    if (outside == long_route_outside::braid)
    {
        wilson(g, r);
        braid(g, r);
    }
    else
        for (auto& f : g.flags)
            f = open_e | open_s;

    const auto bx = mid + 1, by = mid - endpoints.exit;
    const auto at = [&](u32 x, u32 y) { return y*n + x; };
    for (u32 y = 0; y < side; y++)
    {
        g.flags[at(bx - 1, by + y)] &= (u8)~open_e;
        for (u32 x = 0; x < side; x++)
        {
            const auto c = at(bx + x, by + y), l = y*side + x;
            g.flags[c] = 0;
            if (x + 1 < side && lab.is_open(l, l + 1))
                g.connect(c, c + 1);
            if (y + 1 < side && lab.is_open(l, l + side))
                g.connect(c, c + n);
        }
    }
    for (u32 x = 0; x < side; x++)
        g.flags[at(bx + x, by - 1)] &= (u8)~open_s;
    for (auto i = 0u; i <= side; i++)
    {
        g.connect(at(bx - 1 + i, by - 1), at(bx + i, by - 1));
        g.connect(at(bx - 1 + i, by + side), at(bx + i, by + side));
        g.connect(at(bx - 1, by - 1 + i), at(bx - 1, by + i));
        g.connect(at(bx + side, by - 1 + i), at(bx + side, by + i));
    }
    const bool open = entrance == long_route_entrance::open;
    if (open)
        g.connect(at(bx - 1, by + endpoints.entrance), at(bx, by + endpoints.entrance));
    {
        cell_bfs bfs{g};
        bfs.run(at(mid, mid));
        fm_assert(bfs.dist[at(bx, mid)] == (open ? endpoints.cells : (u32)-1));
    }

    const auto m = draw_maze(g);
    draw_map(w, origin, m, (i16)(m.size/TILE_MAX_DIM + 1),
             wall_image_proto{loader.wall_atlas("concrete1", loader_policy::warn), 0});

    const auto origin_pt = point{origin, local_coords{}, {}};
    const auto from = open_point(w, pool, cell_center(origin_pt, Vector2i{(int)mid}));
    const auto to = open_point(w, pool, cell_center(origin_pt, Vector2i{(int)bx, (int)mid}));
    return { from, to, max_dist, endpoints.cells*maze_pitch };
}

} // namespace floormat::mazes
