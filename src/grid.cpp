#include "grid.hpp"
#include "intra-coord.inl"
#include "chunk.hpp"
#include "world.hpp"
#include "compat/atomic.hpp"
#include "compat/function-view.hpp"
#include "compat/spinlock.hpp"
#include <bit>
#include <cr/GrowableArray.h>
#include <mg/Functions.h>

namespace floormat::Grid::detail {

namespace {
constinit Spinlock g_build_seq_lock;
u64 g_build_seq = 0;

constinit Spinlock g_slot_lock;
constinit Array<u32> g_free_slots;
u32 g_slot_count = 0;

u32 take_slot_index()
{
    Locker<Spinlock> guard{g_slot_lock};
    if (!g_free_slots.isEmpty())
    {
        const auto i = g_free_slots.back();
        arrayRemoveSuffix(g_free_slots);
        return i;
    }
    return g_slot_count++;
}

void put_slot_index(u32 i)
{
    Locker<Spinlock> guard{g_slot_lock};
    arrayReserve(g_free_slots, 16);
    arrayAppend(g_free_slots, i);
}
} // namespace

u64 GridBase::next_build_no()
{
    Locker<Spinlock> guard{g_build_seq_lock};
    return ++g_build_seq;
}

GridBase::GridBase(chunk& ch):
    c{&ch}, coord{ch.coord()}
{
}

bool GridBase::is_marked_stale() const
{
    return built_pass_gen == 0;
}

void GridBase::mark_stale()
{
    built_pass_gen = 0;
}

void GridBase::reset_base_for_reuse(chunk& ch)
{
    c = &ch;
    coord = ch.coord();
    neighbors = {};
    built_pass_gen = 0;
    atomic_store(&is_requested_by_reader, 0, memory_order::relaxed);
}

bool GridBase::is_current() const
{
    const auto newer = [&](const chunk& ch) { return ch.pass_gen() > built_pass_gen; };
    // A neighbour that is gone is skipped. world::collect() marks stale the grids that read a deleted chunk.
    if (newer(*c))
        return false;

    auto& w = c->world();
    for (auto off : world::neighbor_offsets)
        if (auto* nb = w.at(coord + off); nb && newer(*nb))
            return false;
    return true;
}

u32 GridBase::pack_bit_index(u32 i, u32 j, u32 div_count)
{
    return j * div_count + i;
}

u32 GridBase::pack_bit_index_from_coord(intra_coord posʹ, u32 div_count)
{
    // xxx todo assumes power of two chunk size
    const auto pos = Vector2ui(Vector2i(posʹ)) >> (u32)(std::countr_zero(chunk_size_xy) - std::countr_zero(div_count));
    // The assert checks each axis, since an out-of-range x with a small y still gives an index below div_count².
    fm_debug3_assert(pos.max() < div_count);
    return pack_bit_index(pos.x(), pos.y(), div_count);
}

std::pair<u32, usize> GridBase::word_and_mask(u32 bit_index)
{
    return { bit_index / (u32)(sizeof(usize)*8), usize{1} << bit_index % (sizeof(usize)*8) };
}

GridBase* free_list::take()
{
    auto* p = list;
    if (p)
    {
        list = p->next;
        p->next = nullptr;
    }
    return p;
}

void free_list::put(GridBase* p)
{
    p->next = list;
    list = p;
}

bool free_list::is_empty() const { return !list; }

u32 free_list::size() const
{
    u32 n = 0;
    for (auto* p = list; p; p = p->next)
        n++;
    return n;
}

grid_slots::grid_slots() noexcept = default;

grid_slots::~grid_slots() noexcept
{
    for (auto* g : slots)
        if (g)
            g->pool->release(g);
}

PoolBase::PoolBase(): slot_index{take_slot_index()}
{
    arrayReserve(grids_in_use, 16);
}

PoolBase::~PoolBase() noexcept
{
    fm_assert(grids_in_use.isEmpty());
    put_slot_index(slot_index);
}

void PoolBase::attach(chunk& c, GridBase* g)
{
    fm_assert(!c.world().is_thread_pool_running());
    fm_debug_assert(g->c == &c && g->in_use_index == (u32)-1);
    g->pool = this;
    g->in_use_index = (u32)grids_in_use.size();
    arrayAppend(grids_in_use, g);
    if (!c._grid_slots)
        c._grid_slots.emplace();
    auto& s = c._grid_slots->slots;
    if (slot_index >= s.size())
        arrayResize(s, ValueInit, slot_index + 1);
    fm_debug_assert(!s[slot_index]);
    s[slot_index] = g;
}

void PoolBase::release(GridBase* g) noexcept
{
    fm_debug_assert(g->pool == this && g->in_use_index < grids_in_use.size() && grids_in_use[g->in_use_index] == g);
    fm_debug_assert(!g->is_listed_to_be_built);
    auto* last = grids_in_use.back();
    grids_in_use[g->in_use_index] = last;
    last->in_use_index = g->in_use_index;
    arrayRemoveSuffix(grids_in_use);
    g->in_use_index = (u32)-1;
    g->c = nullptr;
    freelist.put(g);
}

void PoolBase::detach_all() noexcept
{
    for (auto* g : grids_in_use)
    {
        auto& s = g->c->_grid_slots->slots;
        fm_debug_assert(s[slot_index] == g);
        fm_debug_assert(!g->is_listed_to_be_built);
        s[slot_index] = nullptr;
        g->c = nullptr;
    }
}

GridBase* PoolBase::find(chunk& c) const noexcept
{
    return const_cast<GridBase*>(find(static_cast<const chunk&>(c)));
}

const GridBase* PoolBase::find(const chunk& c) const noexcept
{
    if (!c._grid_slots)
        return nullptr;
    const auto& s = c._grid_slots->slots;
    return slot_index < s.size() ? s[slot_index] : nullptr;
}

void mark_grids_stale(world& w, chunk_coords_ coord) noexcept
{
    for (auto dy = -2; dy <= 2; dy++)
        for (auto dx = -2; dx <= 2; dx++)
        {
            auto* ch = w.at(coord + Vector2i{dx, dy});
            if (!ch || !ch->_grid_slots)
                continue;
            const bool ring2 = Math::abs(dx) == 2 || Math::abs(dy) == 2;
            for (auto* g : ch->_grid_slots->slots)
                if (g && (!ring2 || g->pool->reads_ring2))
                    g->mark_stale();
        }
}

void update_grids_in_place(world& w, chunk_coords_ coord, ArrayView<const rtree_entry> old_entries,
                           ArrayView<const rtree_entry> new_entries)
{
    fm_assert(!w.is_thread_pool_running());
    const auto for_each_grid = [&](i32 radius, auto&& f) {
        for (auto dy = -radius; dy <= radius; dy++)
            for (auto dx = -radius; dx <= radius; dx++)
                if (auto* ch = w.at(coord + Vector2i{dx, dy}); ch && ch->_grid_slots)
                    for (auto* g : ch->_grid_slots->slots)
                        if (g && g->pool->update_grid_in_place)
                            f(g);
    };
    // A cover grid reads the changes of the pass grids around it, so those go first.
    for_each_grid(1, [&](GridBase* g) {
        // Pass::Grid::mark_stale() leaves unmarked the cover grids that read this grid.
        if (!g->pool->reads_ring2 && g->is_marked_stale())
            g->is_changed_in_place = true;
        else if (!g->pool->reads_ring2)
        {
            fm_debug3_assert(g->is_current());
            g->is_changed_in_place = g->pool->update_grid_in_place(g, coord, old_entries, new_entries);
        }
    });
    for_each_grid(2, [&](GridBase* g) {
        if (g->pool->reads_ring2 && !g->is_marked_stale())
            (void)g->pool->update_grid_in_place(g, coord, old_entries, new_entries);
    });
    for_each_grid(1, [](GridBase* g) { g->is_changed_in_place = false; });
}

void cascade_mark_neighbors_stale(
    chunk_coords_ coord,
    function_view<GridBase*(chunk_coords_)> find)
{
    for (auto off : world::neighbor_offsets)
        if (auto* g = find(coord + off))
            g->mark_stale();
}

bool BitView::read(u32 i) const
{
    auto [word, mask] = GridBase::word_and_mask(i);
    return data[word] & mask;
}

void BitView::set(u32 i)
{
    auto [word, mask] = GridBase::word_and_mask(i);
    data[word] |= mask;
}

void BitView::reset(u32 i)
{
    auto [word, mask] = GridBase::word_and_mask(i);
    data[word] &= ~mask;
}

void BitView::write(u32 i, bool value)
{
    auto [word, mask] = GridBase::word_and_mask(i);
    data[word] = value ? data[word] | mask : data[word] & ~mask;
}

} // namespace floormat::Grid::detail
