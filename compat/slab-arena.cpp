#include "slab-arena.hpp"
#include "array-size.hpp"
#include "assert.hpp"
#include "atomic.hpp"
#include "start-lifetime-as.hpp"
#include "superpage.hpp"
#include "valgrind.hpp"
#include "stl/thread.hpp"
#include <bit>
#include <compare>
#include <cstring>
#include <utility>
#include <cr/ArrayView.h>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif
#if fm_LSAN
#include <sanitizer/lsan_interface.h>
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "strerror.hpp"
#include "format.inl"
#include <cr/Debug.h>
#include <cr/StringView.h>
#include <windows.h>
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER 0x00004000
#endif
#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER 0x00040000
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER 0x00000002
#endif
#elifdef __linux__
#include <sys/mman.h>
#endif

namespace floormat::slab::detail {

namespace {

constexpr u32 superpage_bytes = 2 << 20;
constexpr u32 no_superpages = tunables::no_superpages;

usize round_up(usize x, usize multiple)
{
    fm_debug3_assert(std::has_single_bit(multiple));
    return (x + multiple - 1) & ~(multiple - 1);
}

#ifdef _WIN32
// MinGW-w64 declares VirtualAlloc2 only for NTDDI_VERSION >= NTDDI_WIN10_RS4.
using fn_VirtualAlloc2 = PVOID (WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, void*, ULONG);

fn_VirtualAlloc2 find_VirtualAlloc2() noexcept
{
    static const fn_VirtualAlloc2 fn = [] {
        auto* const dll = GetModuleHandleA("kernelbase.dll");
        return dll ? std::bit_cast<fn_VirtualAlloc2>(GetProcAddress(dll, "VirtualAlloc2")) : nullptr;
    }();
    return fn;
}

[[noreturn]] void abort_with_win32_error(const char* what, usize bytes)
{
    char buf[128];
    const auto err = (u32)GetLastError();
    fm_abort("slab::memory_resource: %s of %zu bytes failed: %s (GetLastError 0x%08x)",
             what, bytes, get_win32_error_string(buf, err).data(), (unsigned)err);
}

// Microsoft advises against repeated large-page allocations, which can slow the system once memory is fragmented.
// 0 while large-page commits are enabled, else 1 << 32 | GetLastError() of the commit that disabled them.
volatile u64 large_page_commit_failure = 0;
#endif

bool superpages_enabled()
{
#ifdef _WIN32
    return sizeof(void*) == 8 && is_large_page_commit_enabled() &&
           windows_enable_large_pages().page == superpage_bytes && find_VirtualAlloc2();
#elifdef __linux__
    const superpage_mode mode = linux_superpage_mode();
    return sizeof(void*) == 8 && (mode == superpage_mode::always || mode == superpage_mode::madvise);
#else
    return false;
#endif
}

template<thread_model ThreadModel>
void commit_superpage(arena& a, u32 i, [[maybe_unused]] bool is_large_page_requested)
{
    char* const p = a.base + a.bytes_until_superpages + (usize)i * superpage_bytes;
    const u64 bit = u64{1} << (i % 64);
#ifdef _WIN32
    constexpr ULONG flags = MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER;
    SetLastError(ERROR_SUCCESS);
    const bool is_large_page_commit_tried = is_large_page_requested && is_large_page_commit_enabled();
    if (!is_large_page_commit_tried ||
        !find_VirtualAlloc2()(nullptr, p, superpage_bytes, flags | MEM_LARGE_PAGES, PAGE_READWRITE, nullptr, 0))
    {
        const auto err = (u32)GetLastError();
        u64 failure = 0;
        // A call that skipped the large page commit would undo a concurrent reenable_large_pages().
        if (is_large_page_commit_tried &&
            atomic_compare_exchange(&large_page_commit_failure, failure, u64{1} << 32 | err,
                                    memory_order::relaxed))
        {
            char buf[128], message[320];
            snformat(message, "warning: slab::memory_resource: MEM_LARGE_PAGES commit failed, "
                              "using small pages from now on: {} (GetLastError 0x{:08x})",
                     get_win32_error_string(buf, err), err);
            WARN << message;
        }
        if (!find_VirtualAlloc2()(nullptr, p, superpage_bytes, flags, PAGE_READWRITE, nullptr, 0))
            abort_with_win32_error("commit", superpage_bytes);
    }
    else if constexpr (ThreadModel == thread_model::single_threaded)
        a.large_page_superpage_bitmap[i / 64] |= bit;
    else
        atomic_fetch_or(&a.large_page_superpage_bitmap[i / 64], bit, memory_order::relaxed);
#else
    a.memory.commit((usize)(p - a.memory.data()), superpage_bytes);
    // MADV_HUGEPAGE needs Linux 2.6.38.
#if defined __linux__ && defined MADV_HUGEPAGE
    if (linux_superpage_mode() == superpage_mode::madvise)
        (void)madvise(p, superpage_bytes, MADV_HUGEPAGE);
#endif
#endif
    if constexpr (ThreadModel == thread_model::single_threaded)
    {
        fm_assert(!(a.committed_superpage_bitmap[i / 64] & bit));
        a.committed_superpage_bitmap[i / 64] |= bit;
    }
    else
    {
        const u64 old_word = atomic_fetch_or(&a.committed_superpage_bitmap[i / 64], bit, memory_order::release);
        fm_assert(!(old_word & bit));
    }
}

template<thread_model ThreadModel>
bool is_superpage_committed(const arena& a, u32 i)
{
    if constexpr (ThreadModel == thread_model::single_threaded)
        return a.committed_superpage_bitmap[i / 64] & u64{1} << (i % 64);
    else
        return atomic_load(&a.committed_superpage_bitmap[i / 64], memory_order::acquire) & u64{1} << (i % 64);
}

template<thread_model ThreadModel>
void recommit_arena_bytes(arena& a, usize begin, usize end)
{
#ifndef FM_NO_DEBUG3
    if (a.recommit_test_hook)
        a.recommit_test_hook(a.resource);
#endif
    const usize base_offset = (usize)(a.base - a.memory.data());
    if (a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages)
        a.memory.commit(base_offset + begin, end - begin);
    else
    {
        if (begin < a.bytes_until_superpages)
            a.memory.commit(base_offset + begin, a.bytes_until_superpages - begin);
        const u32 first = begin < a.bytes_until_superpages ? 0
                          : (u32)((begin - a.bytes_until_superpages) / superpage_bytes);
        const u32 last = (u32)(round_up(end - a.bytes_until_superpages, superpage_bytes) / superpage_bytes);
        u64 num_recommits = 0;
        for (u32 i = first; i < last; i++)
            if (!is_superpage_committed<ThreadModel>(a, i))
            {
                commit_superpage<ThreadModel>(a, i, a.is_free_superpage_kept_committed);
                num_recommits++;
            }
        if constexpr (ThreadModel == thread_model::single_threaded)
            a.num_superpage_recommits += num_recommits;
        else if (num_recommits)
            atomic_fetch_add(&a.num_superpage_recommits, num_recommits, memory_order::relaxed);
    }
}

// Commits the bytes [begin, end) from a.base below a.bytes_until_superpages and the 2 MiB pages
// [first_superpage, num_superpages) past it. Earlier superpages may have been decommitted.
template<thread_model ThreadModel>
void commit_arena_bytes(arena& a, usize begin, usize end, u32 first_superpage, u32 num_superpages)
{
    const usize base_offset = (usize)(a.base - a.memory.data());
    if (a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages)
        a.memory.commit(base_offset + begin, end - begin);
    else
    {
        if (begin < a.bytes_until_superpages)
            a.memory.commit(base_offset + begin, a.bytes_until_superpages - begin);
        for (u32 i = first_superpage; i < num_superpages; i++)
            commit_superpage<ThreadModel>(a, i, true);
        if (first_superpage < num_superpages)
        {
            if constexpr (ThreadModel == thread_model::single_threaded)
                a.num_committed_superpages += num_superpages - first_superpage;
            else
                atomic_fetch_add(&a.num_committed_superpages, num_superpages - first_superpage,
                                 memory_order::release);
        }
    }
}

constexpr u32 bytes_per_pagemap_entry = arena::bytes_per_pagemap_entry;
constexpr u32 extent_start_mask = (1u << arena::num_extent_start_bits) - 1;
constexpr u32 no_free_extent = (u32)-1;
constexpr u32 free_extent_entry = arena::free_extent_marker << arena::num_extent_start_bits;
constexpr u32 pending_array_extent_entry = arena::pending_array_extent_marker << arena::num_extent_start_bits;
constexpr u32 min_free_extent_size_log2 = std::countr_zero(bytes_per_pagemap_entry / 16);
constexpr u32 num_free_lists_per_first_level_index_log2 =
    std::countr_zero(arena::num_free_lists_per_first_level_index);

// bump_offset counts 16-byte units in a u32.
constexpr u64 max_pagemap_units_per_extent = (u64{1} << 32) * 16 / bytes_per_pagemap_entry;

// A free extent's pages are those wholly between its first and last 16 bytes. Only they get decommitted.
struct free_extent_state
{
    // Committed bytes in units of bytes_per_pagemap_entry, rounded up. After a split each part keeps at most its
    // own units, since nothing records which pages were committed.
    u32 num_committed_pagemap_units : std::bit_width(max_pagemap_units_per_extent) = 0;
    u32 has_decommitted_pages : 1 = false;
    // Lazily decommitted pages needn't be committed again. release_unused_memory() decommits them.
    u32 has_lazily_decommitted_pages : 1 = false;
    // Automatic passes that visited the extent since it was freed, at most num_counted_decommit_passes().
    u32 num_decommit_passes_since_freed : std::bit_width(arena::max_decommit_delay_in_passes) = 0;
};
static_assert(sizeof(free_extent_state) == sizeof(arena::designated_victim_state));

u32 num_pagemap_units(usize bytes)
{
    return (u32)((bytes + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
}

// first is in 16-byte units.
u32 first_unit_starting_in_extent(u32 first)
{
    return num_pagemap_units((usize)first * 16);
}

free_extent_state remainder_state(free_extent_state state, usize bytes)
{
    const u32 num_units = num_pagemap_units(bytes);
    if (state.num_committed_pagemap_units > num_units)
        state.num_committed_pagemap_units = num_units;
    return state;
}

// The first 16 bytes of a free extent. Offsets and sizes are in 16-byte units.
struct free_extent_header
{
    u32 size, prev, next;
    free_extent_state state;
};
static_assert(sizeof(free_extent_header) == 16);

// The last 16 bytes of a free extent. Offsets are in 16-byte units. arena::decommit_worklist_head's list
// links extents by their ends, since an end locates the footer holding the links.
struct free_extent_footer
{
    u32 start, prev_end, next_end;
};

// In bytes from the arena's base.
struct extent_bounds
{
    usize start, end;
    free_extent_state state;
};

constexpr u32 no_free_list = arena::num_free_lists;

constexpr u32 first_level_index(u32 list)
{
    return list / arena::num_free_lists_per_first_level_index;
}

// Returns the bit of list in second_level_bitmaps[first_level_index(list)].
constexpr u32 second_level_bit(u32 list)
{
    return 1u << list % arena::num_free_lists_per_first_level_index;
}

// Free extents are poisoned under ASan, except while the free extent lists access them.
template<typename T>
T load_from_free_extent(const char* p)
{
    T x;
#if fm_ASAN
    __asan_unpoison_memory_region(p, sizeof(T));
#endif
    std::memcpy(&x, p, sizeof(T));
#if fm_ASAN
    __asan_poison_memory_region(p, sizeof(T));
#endif
    return x;
}

template<typename T>
void store_into_free_extent(char* p, const T& x)
{
#if fm_ASAN
    __asan_unpoison_memory_region(p, sizeof(T));
#endif
    std::memcpy(p, &x, sizeof(T));
#if fm_ASAN
    __asan_poison_memory_region(p, sizeof(T));
#endif
}

u32 load_pagemap_entry(const arena& a, u32 unit)
{
    return atomic_load(&a.pagemap[unit], memory_order::relaxed);
}

void store_pagemap_entry(arena& a, u32 unit, u32 entry)
{
    atomic_store(&a.pagemap[unit], entry, memory_order::relaxed);
}

// Stores entry into the entries of units lying wholly in [start, end).
// Clang 23 reloads a.pagemap after each atomic store through it unless it's copied to a local.
void store_pagemap_entries(arena& a, usize start, usize end, u32 entry)
{
    u32* const pagemap = a.pagemap;
    for (u32 u = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
         u < end / bytes_per_pagemap_entry; u++)
        atomic_store(&pagemap[u], entry, memory_order::relaxed);
}

// Stores entry into the entries of the first two and last two units whose first byte lies in [start, end),
// adding end's offset in its unit to the last. Readers of array and free extents read no other entries.
void store_extent_boundary_entries(arena& a, usize start, usize end, u32 entry)
{
    u32* const pagemap = a.pagemap;
    const u32 first_unit = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    const u32 last_unit = (u32)((end - 1) / bytes_per_pagemap_entry);
    if (last_unit > first_unit)
        atomic_store(&pagemap[first_unit], entry, memory_order::relaxed);
    if (last_unit > first_unit + 1)
        atomic_store(&pagemap[first_unit + 1], entry, memory_order::relaxed);
    if (last_unit > first_unit + 2)
        atomic_store(&pagemap[last_unit - 1], entry, memory_order::relaxed);
    atomic_store(&pagemap[last_unit], entry | (u32)(end % bytes_per_pagemap_entry / 16), memory_order::relaxed);
}

u32 slab_index(u32 entry)
{
    return entry >> arena::num_extent_start_bits;
}

#ifndef FM_NO_DEBUG3
void assert_extent_boundary_entries(const arena& a, usize start, usize end, u32 entry)
{
    const u32 first_unit = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    const u32 last_unit = (u32)((end - 1) / bytes_per_pagemap_entry);
    const u32 units[] = {first_unit, first_unit + 1, last_unit - 1, last_unit};
    for (const u32 unit : units)
        if (unit >= first_unit && unit <= last_unit)
            fm_assert(load_pagemap_entry(a, unit) ==
                      (unit == last_unit ? entry | (u32)(end % bytes_per_pagemap_entry / 16) : entry));
    if (start % bytes_per_pagemap_entry)
        fm_assert((load_pagemap_entry(a, (u32)(start / bytes_per_pagemap_entry)) & extent_start_mask)
                  == start % bytes_per_pagemap_entry / 16);
}
#endif

// The caller holds the arena's lock. The only entry changed without it is that of the first unit starting inside
// a live array, in push_pending_extent(). No lock holder changes that one.
u32 exchange_slab_index(arena& a, u32 unit, u32 slab)
{
    const u32 entry = load_pagemap_entry(a, unit);
    store_pagemap_entry(a, unit, slab << arena::num_extent_start_bits | (entry & extent_start_mask));
    return slab_index(entry);
}

#ifndef FM_NO_DEBUG3
void store_array_extent_size(arena& a, u32 first, u32 bytes)
{
    fm_assert(bytes > 2 * bytes_per_pagemap_entry && bytes <= 32u << 20);
    const u32 unit = (u32)(((usize)first * 16 + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    (void)exchange_slab_index(a, unit + 1, bytes - 1);
    if ((bytes - 1) >> (32 - arena::num_extent_start_bits))
        (void)exchange_slab_index(a, unit, arena::array_extent_size_high_bit_marker);
}

u32 array_extent_bytes(const arena& a, u32 unit, u32 first_slab)
{
    const u32 high_bit = first_slab == arena::array_extent_size_high_bit_marker;
    return (high_bit << (32 - arena::num_extent_start_bits) | slab_index(load_pagemap_entry(a, unit + 1))) + 1;
}
#endif

// Returns where an extent begins inside the unit, in bytes from the arena's base, or 0 when none does.
usize extent_start_in_unit(u32 entry, u32 unit)
{
    const u32 start = entry & extent_start_mask;
    return start ? (usize)unit * bytes_per_pagemap_entry + start * 16 : 0;
}

// Writes slab into the entries of the extent [start, end), only near its boundaries unless slab is a slab index.
// Threads not holding the arena's lock may read an entry at any time, so each store writes its final value.
void write_extent_pagemap_entries(arena& a, usize start, usize end, u32 slab)
{
    const u32 entry = slab << arena::num_extent_start_bits;
    if (slab < arena::array_extent_size_high_bit_marker)
    {
        store_pagemap_entries(a, start, end, entry);
        if (end % bytes_per_pagemap_entry)
            store_pagemap_entry(a, (u32)(end / bytes_per_pagemap_entry),
                                entry | (u32)(end % bytes_per_pagemap_entry / 16));
    }
    else
        store_extent_boundary_entries(a, start, end, entry);
    if (start % bytes_per_pagemap_entry)
    {
        const u32 u = (u32)(start / bytes_per_pagemap_entry);
        store_pagemap_entry(a, u, (load_pagemap_entry(a, u) & ~extent_start_mask) |
                                  (u32)(start % bytes_per_pagemap_entry / 16));
    }
}

// Returns the extent holding [first, first + bytes), whose unused bytes on either side number below
// bytes_per_pagemap_entry.
extent_bounds find_extent(const arena& a, usize first, usize bytes)
{
    const usize bump = (usize)a.bump_offset * 16;
    const u32 u = (u32)(first / bytes_per_pagemap_entry);
    usize start = extent_start_in_unit(load_pagemap_entry(a, u), u);
    if (!start && u > 0)
        start = extent_start_in_unit(load_pagemap_entry(a, u - 1), u - 1);
    if (!start)
        start = (usize)u * bytes_per_pagemap_entry;
    const usize last = first + bytes;
    const u32 v = (u32)(last / bytes_per_pagemap_entry);
    usize end;
    if (last >= bump)
        end = last;
    else if (const usize x = extent_start_in_unit(load_pagemap_entry(a, v), v))
        end = x;
    else if (last % bytes_per_pagemap_entry == 0)
        end = last;
    else if (((usize)v + 1) * bytes_per_pagemap_entry >= bump)
        end = ((usize)v + 1) * bytes_per_pagemap_entry;
    else if (const usize x = extent_start_in_unit(load_pagemap_entry(a, v + 1), v + 1))
        end = x;
    else
        end = ((usize)v + 1) * bytes_per_pagemap_entry;
    fm_assert(start <= first && first - start < bytes_per_pagemap_entry);
    fm_assert(end >= last && end - last < bytes_per_pagemap_entry && end <= bump);
    return {start, end, {}};
}

// Returns the index of the list for free extents of size, which is in 16-byte units.
u32 free_list_of_size(u32 size)
{
    fm_debug_assert(size >= 1u << min_free_extent_size_log2);
    const u32 log2 = (u32)std::bit_width(size) - 1;
    // The shifted size keeps its leading 1 bit, which counts as one first-level index.
    const u32 list = (log2 - min_free_extent_size_log2 - 1) * arena::num_free_lists_per_first_level_index +
                     (size >> (log2 - num_free_lists_per_first_level_index_log2));
    return list < arena::num_free_lists ? list : arena::num_free_lists - 1;
}

free_extent_header load_free_extent_header(const arena& a, u32 start)
{
    return load_from_free_extent<free_extent_header>(a.base + (usize)start * 16);
}

void store_free_extent_header(arena& a, u32 start, const free_extent_header& h)
{
    store_into_free_extent(a.base + (usize)start * 16, h);
}

free_extent_footer load_free_extent_footer(const arena& a, u32 end)
{
    return load_from_free_extent<free_extent_footer>(a.base + (usize)end * 16 - 16);
}

void store_free_extent_footer(arena& a, u32 end, const free_extent_footer& f)
{
    store_into_free_extent(a.base + (usize)end * 16 - 16, f);
}

// end is in bytes.
bool is_free_extent_kept_committed(const arena& a, usize end)
{
    return a.is_free_superpage_kept_committed && a.bytes_until_superpages != no_superpages &&
           end > a.bytes_until_superpages;
}

// Returns whether an automatic pass may decommit the free extent [start, end), in 16-byte units, with this state.
template<decommit_policy DecommitPolicy>
bool is_free_extent_decommittable(const arena& a, u32 start, u32 end, free_extent_state state)
{
    return DecommitPolicy != decommit_policy::none && state.num_committed_pagemap_units &&
           (u64)(end - start) * 16 >= a.min_decommitted_extent_bytes &&
           !is_free_extent_kept_committed(a, (usize)end * 16);
}

// Returns num_decommit_passes_since_freed for an extent that a pass was free to decommit. It is at least 1,
// because allocate_extent() takes 0 to mean that no pass visited the extent since it was freed.
u32 num_counted_decommit_passes(const arena& a)
{
    return a.decommit_delay_in_passes ? a.decommit_delay_in_passes : 1;
}

// size is in 16-byte units.
u64 committed_free_extent_bytes(u32 size, free_extent_state state)
{
    const u64 bytes = (u64)size * 16;
    const u64 committed_bytes = (u64)state.num_committed_pagemap_units * bytes_per_pagemap_entry;
    return committed_bytes < bytes ? committed_bytes : bytes;
}

// Returns whether automatic decommitting visits a free extent with this state. is_decommittable is
// is_free_extent_decommittable() of the extent.
template<decommit_policy DecommitPolicy>
bool is_on_decommit_worklist(const arena& a, free_extent_state state, bool is_decommittable)
{
    return DecommitPolicy != decommit_policy::none &&
           (state.num_decommit_passes_since_freed < a.decommit_delay_in_passes || is_decommittable);
}

void push_onto_decommit_worklist(arena& a, u32 start, u32 end)
{
    const u32 next_end = a.decommit_worklist_head;
    store_free_extent_footer(a, end, {start, no_free_extent, next_end});
    if (next_end != no_free_extent)
    {
        free_extent_footer next = load_free_extent_footer(a, next_end);
        next.prev_end = end;
        store_free_extent_footer(a, next_end, next);
    }
    else
        a.decommit_worklist_tail = end;
    a.decommit_worklist_head = end;
}

void remove_from_decommit_worklist(arena& a, u32 end)
{
    const free_extent_footer f = load_free_extent_footer(a, end);
    if (f.prev_end != no_free_extent)
    {
        free_extent_footer prev = load_free_extent_footer(a, f.prev_end);
        fm_debug3_assert(prev.next_end == end);
        prev.next_end = f.next_end;
        store_free_extent_footer(a, f.prev_end, prev);
    }
    else
    {
        fm_debug3_assert(a.decommit_worklist_head == end);
        a.decommit_worklist_head = f.next_end;
    }
    if (f.next_end != no_free_extent)
    {
        free_extent_footer next = load_free_extent_footer(a, f.next_end);
        next.prev_end = f.prev_end;
        store_free_extent_footer(a, f.next_end, next);
    }
    else
    {
        fm_debug3_assert(a.decommit_worklist_tail == end);
        a.decommit_worklist_tail = f.prev_end;
    }
}

// The bounds are in 16-byte units.
template<decommit_policy DecommitPolicy>
void insert_into_free_list(arena& a, u32 start, u32 end, free_extent_state state)
{
    const u32 list = free_list_of_size(end - start), fl = first_level_index(list), bit = second_level_bit(list);
    const bool is_list_empty = !(a.free_extent_lists.second_level_bitmaps[fl] & bit);
    const u32 next = is_list_empty ? no_free_extent : a.free_extent_lists.first_extents[list];
    store_free_extent_header(a, start, {end - start, no_free_extent, next, state});
    if constexpr (DecommitPolicy == decommit_policy::none)
        store_into_free_extent(a.base + (usize)end * 16 - 16, start);
    else
    {
        const bool is_decommittable = is_free_extent_decommittable<DecommitPolicy>(a, start, end, state);
        if (is_decommittable)
            a.decommittable_free_extent_bytes += committed_free_extent_bytes(end - start, state);
        if (is_on_decommit_worklist<DecommitPolicy>(a, state, is_decommittable))
            push_onto_decommit_worklist(a, start, end);
        else
            store_into_free_extent(a.base + (usize)end * 16 - 16, start);
    }
    if (next != no_free_extent)
    {
        free_extent_header h = load_free_extent_header(a, next);
        h.prev = start;
        store_free_extent_header(a, next, h);
    }
    a.free_extent_lists.first_extents[list] = start;
    a.free_extent_lists.second_level_bitmaps[fl] |= bit;
    a.free_extent_lists.first_level_bitmap |= 1u << fl;
    a.free_extent_bytes += (u64)(end - start) * 16;
}

template<decommit_policy DecommitPolicy>
void remove_from_free_list(arena& a, u32 start)
{
    const free_extent_header h = load_free_extent_header(a, start);
#ifndef FM_NO_DEBUG3
    assert_extent_boundary_entries(a, (usize)start * 16, ((usize)start + h.size) * 16, free_extent_entry);
#endif
    if constexpr (DecommitPolicy != decommit_policy::none)
    {
        const bool is_decommittable =
            is_free_extent_decommittable<DecommitPolicy>(a, start, start + h.size, h.state);
        if (is_decommittable)
            a.decommittable_free_extent_bytes -= committed_free_extent_bytes(h.size, h.state);
        if (is_on_decommit_worklist<DecommitPolicy>(a, h.state, is_decommittable))
            remove_from_decommit_worklist(a, start + h.size);
    }
    a.free_extent_bytes -= (u64)h.size * 16;
    const u32 list = free_list_of_size(h.size), fl = first_level_index(list);
    if (h.prev != no_free_extent)
    {
        free_extent_header prev = load_free_extent_header(a, h.prev);
        prev.next = h.next;
        store_free_extent_header(a, h.prev, prev);
    }
    else
        a.free_extent_lists.first_extents[list] = h.next;
    if (h.next != no_free_extent)
    {
        free_extent_header next = load_free_extent_header(a, h.next);
        next.prev = h.prev;
        store_free_extent_header(a, h.next, next);
    }
    else if (h.prev == no_free_extent)
    {
        a.free_extent_lists.second_level_bitmaps[fl] &= ~second_level_bit(list);
        if (!a.free_extent_lists.second_level_bitmaps[fl])
            a.free_extent_lists.first_level_bitmap &= ~(1u << fl);
    }
}

// Returns the first nonempty free list whose extents all hold at least size 16-byte units, or no_free_list.
// As with TLSF's mapping_search(), it may skip the size's own list.
u32 find_suitable_free_list(const arena& a, usize size)
{
    const u32 log2 = (u32)std::bit_width(size) - 1;
    const usize rounded = size + (usize{1} << (log2 - num_free_lists_per_first_level_index_log2)) - 1;
    fm_assert((u32)std::bit_width(rounded) - 1 - min_free_extent_size_log2
              < arena::num_first_level_indexes);
    const u32 list = free_list_of_size((u32)rounded);
    u32 fl = first_level_index(list);
    u32 sl_bitmap = a.free_extent_lists.second_level_bitmaps[fl] & ~(second_level_bit(list) - 1);
    if (!sl_bitmap)
    {
        const u32 fl_bitmap = fl + 1 < arena::num_first_level_indexes
                              ? a.free_extent_lists.first_level_bitmap & ~0u << (fl + 1) : 0;
        if (!fl_bitmap)
            return no_free_list;
        fl = (u32)std::countr_zero(fl_bitmap);
        sl_bitmap = a.free_extent_lists.second_level_bitmaps[fl];
    }
    return fl * arena::num_free_lists_per_first_level_index + (u32)std::countr_zero(sl_bitmap);
}

template<decommit_policy DecommitPolicy>
extent_bounds take_first_free_extent(arena& a, u32 list)
{
    const u32 start = a.free_extent_lists.first_extents[list];
    const auto h = load_free_extent_header(a, start);
    remove_from_free_list<DecommitPolicy>(a, start);
    return {(usize)start * 16, ((usize)start + h.size) * 16, h.state};
}

void subtract_from_net_bytes_freed(arena& a, u64 bytes)
{
    a.net_bytes_freed_since_decommitting -= bytes < a.net_bytes_freed_since_decommitting
                                            ? bytes : a.net_bytes_freed_since_decommitting;
}

bool has_designated_victim(const arena& a)
{
    return a.designated_victim_end != 0;
}

template<decommit_policy DecommitPolicy>
extent_bounds take_designated_victim(arena& a)
{
    const u32 start = a.designated_victim_start, end = a.designated_victim_end;
    const auto state = std::bit_cast<free_extent_state>(a.designated_victim_state);
    if (is_free_extent_decommittable<DecommitPolicy>(a, start, end, state))
        a.decommittable_free_extent_bytes -= committed_free_extent_bytes(end - start, state);
    a.free_extent_bytes -= (u64)(end - start) * 16;
    a.designated_victim_end = 0;
    return {(usize)start * 16, (usize)end * 16, state};
}

// start is in 16-byte units.
template<decommit_policy DecommitPolicy>
extent_bounds take_free_extent_at(arena& a, u32 start)
{
    if (has_designated_victim(a) && start == a.designated_victim_start)
        return take_designated_victim<DecommitPolicy>(a);
    else
    {
        const auto h = load_free_extent_header(a, start);
        remove_from_free_list<DecommitPolicy>(a, start);
        return {(usize)start * 16, ((usize)start + h.size) * 16, h.state};
    }
}

// A pass zeroes the count of an extent without a whole page to decommit, though its pages stay committed.
u32 num_committed_pagemap_units(const extent_bounds& e)
{
    return e.state.has_decommitted_pages || e.state.has_lazily_decommitted_pages
           ? e.state.num_committed_pagemap_units : num_pagemap_units(e.end - e.start);
}

// Returns the extent [start, end) merged with the free extents on either side, which leave their lists.
template<decommit_policy DecommitPolicy>
[[fm_always_inline]] extent_bounds merge_with_adjacent_free_extents(arena& a, usize start, usize end,
                                                                    free_extent_state state)
{
#if fm_ASAN
    __asan_poison_memory_region(a.base + start, end - start);
#endif
    usize merged_start = start, merged_end = end, largest_part_bytes = end - start;
    u32 num_committed_units = state.num_committed_pagemap_units;
    // The largest part decides num_decommit_passes_since_freed, so small frees can't keep large extents committed.
    // Free extents keep their end pages committed, so each old boundary adds a committed unit.
    if (start > 0 && slab_index(load_pagemap_entry(a, (u32)((start - 1) / bytes_per_pagemap_entry)))
                     == arena::free_extent_marker)
    {
        // The designated victim has no footer.
        const u32 prev_start = has_designated_victim(a) && start == (usize)a.designated_victim_end * 16
                               ? a.designated_victim_start
                               : load_from_free_extent<u32>(a.base + start - 16);
        const extent_bounds prev = take_free_extent_at<DecommitPolicy>(a, prev_start);
        merged_start = prev.start;
        state.has_decommitted_pages |= prev.state.has_decommitted_pages;
        state.has_lazily_decommitted_pages |= prev.state.has_lazily_decommitted_pages;
        num_committed_units += num_committed_pagemap_units(prev) + 1;
        if (start - merged_start > largest_part_bytes)
        {
            largest_part_bytes = start - merged_start;
            state.num_decommit_passes_since_freed = prev.state.num_decommit_passes_since_freed;
        }
    }
    if (end < (usize)a.bump_offset * 16 &&
        slab_index(load_pagemap_entry(a, (u32)((end + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry)))
        == arena::free_extent_marker)
    {
        const extent_bounds next = take_free_extent_at<DecommitPolicy>(a, (u32)(end / 16));
        merged_end = next.end;
        state.has_decommitted_pages |= next.state.has_decommitted_pages;
        state.has_lazily_decommitted_pages |= next.state.has_lazily_decommitted_pages;
        num_committed_units += num_committed_pagemap_units(next) + 1;
        if (merged_end - end > largest_part_bytes)
            state.num_decommit_passes_since_freed = next.state.num_decommit_passes_since_freed;
    }
    const u32 num_units = num_pagemap_units(merged_end - merged_start);
    state.num_committed_pagemap_units = num_committed_units < num_units ? num_committed_units : num_units;
    store_extent_boundary_entries(a, merged_start, merged_end, free_extent_entry);
    return {merged_start, merged_end, state};
}

// Puts the extent [start, end) on a free list, merged with the free extents on either side.
template<decommit_policy DecommitPolicy>
void put_extent_on_free_list(arena& a, usize start, usize end, free_extent_state state)
{
    const extent_bounds e = merge_with_adjacent_free_extents<DecommitPolicy>(a, start, end, state);
    insert_into_free_list<DecommitPolicy>(a, (u32)(e.start / 16), (u32)(e.end / 16), e.state);
}

// Puts the extent [start, end), whose pages are all committed, on a free list.
template<decommit_policy DecommitPolicy>
void put_extent_on_free_list(arena& a, usize start, usize end)
{
    free_extent_state state;
    state.num_committed_pagemap_units = num_pagemap_units(end - start);
    put_extent_on_free_list<DecommitPolicy>(a, start, end, state);
}

// Keeps other threads from merging with or taking the free extent [start, end), which is on no list.
void mark_unlisted_free_extent(arena& a, usize start, usize end, u32 marker)
{
    const u32 first_unit = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    const u32 last_unit = (u32)((end - 1) / bytes_per_pagemap_entry);
    const u32 first_slab = exchange_slab_index(a, first_unit, marker);
    const u32 last_slab =
        last_unit != first_unit ? exchange_slab_index(a, last_unit, marker) : first_slab;
    fm_assert(first_slab == arena::free_extent_marker && last_slab == arena::free_extent_marker);
    a.num_unlisted_free_extents++;
}

// Puts the free extent [start, end) that mark_unlisted_free_extent() marked with marker on a free list.
template<decommit_policy DecommitPolicy>
void relist_free_extent(arena& a, usize start, usize end, u32 marker, free_extent_state state)
{
    const u32 first_unit = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    const u32 last_unit = (u32)((end - 1) / bytes_per_pagemap_entry);
    fm_assert(slab_index(load_pagemap_entry(a, first_unit)) == marker &&
              slab_index(load_pagemap_entry(a, last_unit)) == marker);
    a.num_unlisted_free_extents--;
    put_extent_on_free_list<DecommitPolicy>(a, start, end, state);
}

// No listed free extent is adjacent to the designated victim, since extents merge with it before they are listed.
template<decommit_policy DecommitPolicy>
void relist_designated_victim(arena& a)
{
    if (has_designated_victim(a))
    {
        const extent_bounds e = take_designated_victim<DecommitPolicy>(a);
        insert_into_free_list<DecommitPolicy>(a, (u32)(e.start / 16), (u32)(e.end / 16), e.state);
    }
}

// Makes the free extent [start, end) the designated victim. There must be none.
template<decommit_policy DecommitPolicy>
void make_designated_victim(arena& a, usize start, usize end, free_extent_state state)
{
    fm_debug3_assert(!has_designated_victim(a) && !state.has_decommitted_pages);
    const u32 start_offset = (u32)(start / 16), end_offset = (u32)(end / 16);
    if (is_free_extent_decommittable<DecommitPolicy>(a, start_offset, end_offset, state))
        a.decommittable_free_extent_bytes += committed_free_extent_bytes(end_offset - start_offset, state);
    a.free_extent_bytes += end - start;
    a.designated_victim_start = start_offset;
    a.designated_victim_end = end_offset;
    a.designated_victim_state = std::bit_cast<u32>(state);
}

// Returns a free extent holding bytes at a multiple of alignment, taken off its list or the designated victim, or
// {0, 0} if none is found. Like find_suitable_free_list(), it may miss an extent that fits.
template<decommit_policy DecommitPolicy>
[[fm_always_inline]] extent_bounds take_fitting_free_extent(arena& a, u32 bytes, u32 alignment)
{
    const u32 padding = alignment > 16 ? alignment - 16 : 0;
    const bool has_fitting_designated_victim =
        has_designated_victim(a) &&
        round_up((usize)a.designated_victim_start * 16, alignment) + bytes <= (usize)a.designated_victim_end * 16;
    // The designated victim is taken as if it were the first extent on its list.
    const u32 designated_victim_list =
        has_fitting_designated_victim ? free_list_of_size(a.designated_victim_end - a.designated_victim_start)
                                      : no_free_list;
    const auto take_suitable_extent = [&] [[fm_always_inline]] () -> extent_bounds {
        const u32 suitable_list = find_suitable_free_list(a, ((usize)bytes + padding) / 16);
        if (has_fitting_designated_victim && designated_victim_list <= suitable_list)
            return take_designated_victim<DecommitPolicy>(a);
        else if (suitable_list != no_free_list)
            return take_first_free_extent<DecommitPolicy>(a, suitable_list);
        else
            return {};
    };
    // find_suitable_free_list() may skip the list for bytes' own size, which holds pools' given-back slabs.
    const u32 own_list = free_list_of_size(bytes / 16);
    if (designated_victim_list == own_list)
        return take_designated_victim<DecommitPolicy>(a);
    else if (!(a.free_extent_lists.second_level_bitmaps[first_level_index(own_list)] & second_level_bit(own_list)))
        return take_suitable_extent();
    else
    {
        const u32 start = a.free_extent_lists.first_extents[own_list];
        const auto h = load_free_extent_header(a, start);
        const usize end = ((usize)start + h.size) * 16;
        if (round_up((usize)start * 16, alignment) + bytes <= end)
        {
            remove_from_free_list<DecommitPolicy>(a, start);
            return {(usize)start * 16, end, h.state};
        }
        else
            return take_suitable_extent();
    }
}

template<decommit_policy DecommitPolicy>
[[fm_noinline]] extent_bounds take_fitting_free_extent_from_all_lists(arena& a, u32 bytes, u32 alignment)
{
    for (u32 fl = 0; fl < arena::num_first_level_indexes; fl++)
        for (u32 lists = a.free_extent_lists.second_level_bitmaps[fl]; lists; lists &= lists - 1)
        {
            const u32 list = fl * arena::num_free_lists_per_first_level_index + (u32)std::countr_zero(lists);
            for (u32 start = a.free_extent_lists.first_extents[list]; start != no_free_extent; )
            {
                const auto h = load_free_extent_header(a, start);
                const usize first = round_up((usize)start * 16, alignment);
                const usize end = ((usize)start + h.size) * 16;
                if (first + bytes <= end)
                {
                    remove_from_free_list<DecommitPolicy>(a, start);
                    return {(usize)start * 16, end, h.state};
                }
                else
                    start = h.next;
            }
        }
    return {};
}

// The last extent ends at bump_offset. Returns {0, 0} when it is in use or there is none.
template<decommit_policy DecommitPolicy>
extent_bounds take_last_extent_if_free(arena& a)
{
    const usize bump = (usize)a.bump_offset * 16;
    if (has_designated_victim(a) && a.designated_victim_end == a.bump_offset)
        return take_designated_victim<DecommitPolicy>(a);
    else if (!bump || slab_index(load_pagemap_entry(a, (u32)((bump - 1) / bytes_per_pagemap_entry)))
                      != arena::free_extent_marker)
        return {};
    else
    {
        const u32 start = load_from_free_extent<u32>(a.base + bump - 16);
        const free_extent_state state = load_free_extent_header(a, start).state;
        remove_from_free_list<DecommitPolicy>(a, start);
        return {(usize)start * 16, bump, state};
    }
}

// The first bytes of an uncoalesced array extent. Offsets are in 16-byte units from the arena's base.
struct uncoalesced_array_extent_header
{
    u32 next, end;
    bool is_merged_into_free_extent;
};

// Returns the extent's size, which can exceed bytes by the unused bytes beside the array. The bytes are
// those allocate_extent() got for the array extent at first.
usize push_uncoalesced_array_extent(arena& a, u32 first, u32 bytes)
{
    const usize first_byte = (usize)first * 16;
    const extent_bounds e = find_extent(a, first_byte, bytes);
    // is_uncoalesced_array_extent_at() reads the marker at the payload's first unit from the extent's start.
    fm_debug3_assert((e.start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry ==
                     (first_byte + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    const u32 parity = (u32)(a.num_automatic_decommit_passes & 1);
    const u32 marker = arena::freed_array_extent_markers[parity];
    (void)exchange_slab_index(
        a, (u32)((first_byte + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry), marker);
    // is_preceded_by_uncoalesced_array_extent() reads this marker from the next extent's start.
    (void)exchange_slab_index(a, (u32)((e.end - 1) / bytes_per_pagemap_entry), marker);
#if fm_ASAN
    __asan_poison_memory_region(a.base + e.start, e.end - e.start);
#endif
    const u32 list = free_list_of_size(bytes / 16), fl = first_level_index(list), bit = second_level_bit(list);
    auto& lists = a.uncoalesced_array_extent_lists[parity];
    const u32 next = lists.second_level_bitmaps[fl] & bit ? lists.first_extents[list] : (u32)-1;
    store_into_free_extent(a.base + e.start, uncoalesced_array_extent_header{next, (u32)(e.end / 16), false});
    lists.first_extents[list] = (u32)(e.start / 16);
    lists.second_level_bitmaps[fl] |= bit;
    lists.first_level_bitmap |= 1u << fl;
    a.num_uncoalesced_array_extents++;
    a.uncoalesced_array_extent_bytes += e.end - e.start;
    return e.end - e.start;
}

// Returns whether find_extent() would return [start, end) for the bytes at first.
bool is_fitting_extent(usize start, usize end, usize first, usize bytes)
{
    const usize last = first + bytes;
    return first - start < bytes_per_pagemap_entry && last <= end && end - last < bytes_per_pagemap_entry;
}

// next is the next field of the header of list's first extent.
void remove_first_uncoalesced_array_extent(arena& a, u32 parity, u32 list, u32 next)
{
    auto& lists = a.uncoalesced_array_extent_lists[parity];
    lists.first_extents[list] = next;
    if (next == (u32)-1)
    {
        const u32 fl = first_level_index(list);
        lists.second_level_bitmaps[fl] &= ~second_level_bit(list);
        if (!lists.second_level_bitmaps[fl])
            lists.first_level_bitmap &= ~(1u << fl);
    }
}

// Allocates the uncoalesced array extent [start, end), taken off its list, for the array at first.
[[fm_always_inline]] void allocate_uncoalesced_array_extent(arena& a, usize start, usize end, u32 parity,
                                                            [[maybe_unused]] usize first,
                                                            [[maybe_unused]] u32 array_bytes)
{
    a.num_uncoalesced_array_extents--;
    a.uncoalesced_array_extent_bytes -= end - start;
    // Arrays of the other parity were freed before the last automatic pass, which zeroed
    // net_bytes_freed_since_decommitting.
    if (parity == (u32)(a.num_automatic_decommit_passes & 1))
        subtract_from_net_bytes_freed(a, end - start);
    const u32 marker = arena::freed_array_extent_markers[parity];
    const u32 unit = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    const u32 old_slab = exchange_slab_index(a, unit, arena::array_extent_marker);
    fm_assert(old_slab == marker);
    [[maybe_unused]] const u32 old_last_slab = exchange_slab_index(
        a, (u32)((end - 1) / bytes_per_pagemap_entry), arena::array_extent_marker);
    fm_debug3_assert(old_last_slab == marker);
#ifndef FM_NO_DEBUG3
    (void)exchange_slab_index(a, unit + 1, arena::array_extent_marker);
    store_array_extent_size(a, (u32)(first / 16), array_bytes);
#endif
}

// Each test reads the header of another freed array, likely a cache miss.
constexpr u32 max_uncoalesced_array_extents_tested = 8;

// As take_uncoalesced_array_extent(), testing up to max_uncoalesced_array_extents_tested on list of each parity.
[[fm_noinline]] u32 take_uncoalesced_array_extent_of_either_parity(arena& a, u32 bytes, u32 alignment, u32 list,
                                                                   u32 array_bytes)
{
    const u32 pass_parity = (u32)(a.num_automatic_decommit_passes & 1);
    for (u32 j = 0; j < 2; j++)
    {
        const u32 parity = pass_parity ^ j;
        const auto& lists = a.uncoalesced_array_extent_lists[parity];
        if (!(lists.second_level_bitmaps[first_level_index(list)] & second_level_bit(list)))
            continue;
        u32 previous = (u32)-1, current = lists.first_extents[list];
        for (u32 i = 0; i < max_uncoalesced_array_extents_tested && current != (u32)-1; i++)
        {
            const usize start = (usize)current * 16;
            const auto h = load_from_free_extent<uncoalesced_array_extent_header>(a.base + start);
            const usize end = (usize)h.end * 16, first = round_up(start, alignment);
            if (!is_fitting_extent(start, end, first, bytes))
            {
                previous = current;
                current = h.next;
            }
            else
            {
                if (previous == (u32)-1)
                    remove_first_uncoalesced_array_extent(a, parity, list, h.next);
                else
                {
                    char* const p = a.base + (usize)previous * 16;
                    auto previous_header = load_from_free_extent<uncoalesced_array_extent_header>(p);
                    previous_header.next = h.next;
                    store_into_free_extent(p, previous_header);
                }
                allocate_uncoalesced_array_extent(a, start, end, parity, first, array_bytes);
                return (u32)(first / 16);
            }
        }
    }
    return (u32)-1;
}

// Returns the offset in 16-byte units of bytes at a multiple of alignment, in an uncoalesced array extent on a
// list for bytes, taken off it, or (u32)-1 when none of the first max_uncoalesced_array_extents_tested fits.
u32 take_uncoalesced_array_extent(arena& a, u32 bytes, u32 alignment, u32 array_bytes)
{
    const u32 list = free_list_of_size(bytes / 16), fl = first_level_index(list), bit = second_level_bit(list);
    u32 parity = (u32)(a.num_automatic_decommit_passes & 1);
    if (!(a.uncoalesced_array_extent_lists[parity].second_level_bitmaps[fl] & bit))
    {
        parity ^= 1;
        if (!(a.uncoalesced_array_extent_lists[parity].second_level_bitmaps[fl] & bit))
            return (u32)-1;
    }
    const usize start = (usize)a.uncoalesced_array_extent_lists[parity].first_extents[list] * 16;
    const auto h = load_from_free_extent<uncoalesced_array_extent_header>(a.base + start);
    const usize end = (usize)h.end * 16, first = round_up(start, alignment);
    if (is_fitting_extent(start, end, first, bytes))
    {
        // The next allocation from the list reads the header there.
        if (h.next != (u32)-1)
            __builtin_prefetch(a.base + (usize)h.next * 16, 1);
        remove_first_uncoalesced_array_extent(a, parity, list, h.next);
        allocate_uncoalesced_array_extent(a, start, end, parity, first, array_bytes);
        return (u32)(first / 16);
    }
    else
        return take_uncoalesced_array_extent_of_either_parity(a, bytes, alignment, list, array_bytes);
}

// Returns the first extent of the uncoalesced array extent list that starts at first, after reversing the list.
u32 reverse_uncoalesced_array_extent_list(arena& a, u32 first)
{
    u32 reversed = (u32)-1;
    while (first != (u32)-1)
    {
        char* const p = a.base + (usize)first * 16;
        auto h = load_from_free_extent<uncoalesced_array_extent_header>(p);
        const u32 next = h.next;
        if (next != (u32)-1)
            __builtin_prefetch(a.base + (usize)next * 16, 1);
        h.next = reversed;
        store_into_free_extent(p, h);
        reversed = first;
        first = next;
    }
    return reversed;
}

bool is_marker_of_array_to_merge(u32 slab, const u32 (&markers_of_arrays_to_merge)[2])
{
    return slab == markers_of_arrays_to_merge[0] || slab == markers_of_arrays_to_merge[1];
}

// start is an extent boundary in bytes.
bool is_uncoalesced_array_extent_at(const arena& a, usize start, const u32 (&markers_of_arrays_to_merge)[2])
{
    const u32 unit = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
    return start < (usize)a.bump_offset * 16 &&
           is_marker_of_array_to_merge(slab_index(load_pagemap_entry(a, unit)), markers_of_arrays_to_merge);
}

bool is_preceded_by_uncoalesced_array_extent(const arena& a, usize start,
                                             const u32 (&markers_of_arrays_to_merge)[2])
{
    const u32 unit = (u32)((start - 1) / bytes_per_pagemap_entry);
    return start > 0 &&
           is_marker_of_array_to_merge(slab_index(load_pagemap_entry(a, unit)), markers_of_arrays_to_merge);
}

// Merges each run of adjacent uncoalesced array extents into one free extent. Without
// is_every_freed_array_merged, arrays freed since the last automatic pass stay on their lists.
template<decommit_policy DecommitPolicy>
void coalesce_array_extents(arena& a, bool is_every_freed_array_merged,
                            u32 requested_bytes = 0, u32 alignment = 16)
{
    // Lists start with their newest extent. Passes that stop early decommit extents listed longest ago first.
    const bool is_oldest_extent_listed_first =
        DecommitPolicy == decommit_policy::committed_free_byte_watermarks;
    const u32 pass_parity = (u32)(a.num_automatic_decommit_passes & 1);
    // Both are the marker of the arrays the last automatic pass kept when the others stay listed.
    const u32 markers_of_arrays_to_merge[2] = {
        arena::freed_array_extent_markers[pass_parity ^ 1],
        arena::freed_array_extent_markers[pass_parity ^ !is_every_freed_array_merged],
    };
    // The arrays the last automatic pass kept, freed longer ago, go first.
    for (u32 j = 0; j < 1u + is_every_freed_array_merged; j++)
    {
        const u32 parity = pass_parity ^ 1 ^ j;
        auto& lists = a.uncoalesced_array_extent_lists[parity];
        // Runs of the arrays the last automatic pass kept count as visited by it.
        free_extent_state state;
        state.num_decommit_passes_since_freed = parity != pass_parity;
        u32 num_extents_taken_off_lists = 0;
        usize bytes_taken_off_lists = 0;
        // Listing a merged extent overwrites no header this loop reads later.
        for (u32 first_level_bits = std::exchange(lists.first_level_bitmap, 0u); first_level_bits;
             first_level_bits &= first_level_bits - 1)
        {
            const u32 fl = (u32)std::countr_zero(first_level_bits);
            for (u32 bits = std::exchange(lists.second_level_bitmaps[fl], 0u); bits; bits &= bits - 1)
            {
                u32 first = lists.first_extents[fl * arena::num_free_lists_per_first_level_index +
                                                (u32)std::countr_zero(bits)];
                if (is_oldest_extent_listed_first)
                    first = reverse_uncoalesced_array_extent_list(a, first);
                while (first != (u32)-1)
                {
                    const usize start = (usize)first * 16;
                    const auto h = load_from_free_extent<uncoalesced_array_extent_header>(a.base + start);
                    if (h.next != (u32)-1)
                        __builtin_prefetch(a.base + (usize)h.next * 16);
                    num_extents_taken_off_lists++;
                    bytes_taken_off_lists += (usize)h.end * 16 - start;
                    // Only a run's first extent puts it on a free list. That can change the pagemap entry read for
                    // the second extent, so the walk flags the extents it merges.
                    if (!h.is_merged_into_free_extent &&
                        !is_preceded_by_uncoalesced_array_extent(a, start, markers_of_arrays_to_merge))
                    {
                        usize end = (usize)h.end * 16;
                        while (is_uncoalesced_array_extent_at(a, end, markers_of_arrays_to_merge))
                        {
                            auto successor = load_from_free_extent<uncoalesced_array_extent_header>(a.base + end);
                            successor.is_merged_into_free_extent = true;
                            store_into_free_extent(a.base + end, successor);
                            end = (usize)successor.end * 16;
                        }
                        state.num_committed_pagemap_units = num_pagemap_units(end - start);
                        const extent_bounds e =
                            merge_with_adjacent_free_extents<DecommitPolicy>(a, start, end, state);
                        const u32 size = (u32)((e.end - e.start) / 16);
                        // The extent that a search for requested_bytes takes next stays off the free lists.
                        if (requested_bytes && round_up(e.start, alignment) + requested_bytes <= e.end &&
                            !e.state.has_decommitted_pages &&
                            (!has_designated_victim(a) ||
                             free_list_of_size(size) <=
                             free_list_of_size(a.designated_victim_end - a.designated_victim_start)))
                        {
                            relist_designated_victim<DecommitPolicy>(a);
                            make_designated_victim<DecommitPolicy>(a, e.start, e.end, e.state);
                        }
                        else
                            insert_into_free_list<DecommitPolicy>(a, (u32)(e.start / 16), (u32)(e.end / 16),
                                                                  e.state);
                    }
                    first = h.next;
                }
            }
        }
        a.num_uncoalesced_array_extents -= num_extents_taken_off_lists;
        a.uncoalesced_array_extent_bytes -= bytes_taken_off_lists;
    }
}

struct pending_extent_header
{
    u32 next, bytes;
};

constexpr u32 no_pending_extent = (u32)-1;

// Frees an extent as deallocate_extent() does. The caller holds the arena's lock.
template<decommit_policy DecommitPolicy>
[[fm_always_inline]] void deallocate_extent_under_lock(arena& a, u32 first, u32 bytes, bool is_array)
{
    usize extent_bytes;
    if (is_array)
    {
        atomic_store(&a.num_allocated_array_extents, a.num_allocated_array_extents - 1, memory_order::relaxed);
        extent_bytes = push_uncoalesced_array_extent(a, first, bytes);
    }
    else
    {
        const extent_bounds e = find_extent(a, (usize)first * 16, bytes);
        put_extent_on_free_list<DecommitPolicy>(a, e.start, e.end);
        extent_bytes = e.end - e.start;
    }
    a.net_bytes_freed_since_decommitting += extent_bytes;
}

// The caller holds the arena's lock.
template<decommit_policy DecommitPolicy>
void free_pending_extents(arena& a)
{
    u32 first = atomic_exchange(&a.first_pending_extent, no_pending_extent, memory_order::acquire);
    while (first != no_pending_extent)
    {
        const auto h = load_from_free_extent<pending_extent_header>(a.base + (usize)first * 16);
        const u32 slab = slab_index(load_pagemap_entry(a, first_unit_starting_in_extent(first)));
        const bool is_array = slab == arena::pending_array_extent_marker;
        // Fails when a lock holder freed the same array too, which overwrote pending_array_extent_marker.
        fm_assert(is_array || slab < arena::array_extent_size_high_bit_marker);
        deallocate_extent_under_lock<DecommitPolicy>(a, first, h.bytes, is_array);
        first = h.next;
    }
}

// Returns false when another thread holds the arena's lock.
bool try_lock_arena(arena& a)
{
    u32 is_locked = 0;
    return atomic_compare_exchange(&a.is_locked, is_locked, 1u, memory_order::acquire);
}

template<thread_model ThreadModel>
void lock_arena(arena& a)
{
    if constexpr (ThreadModel == thread_model::multi_threaded)
        while (!try_lock_arena(a))
            while (atomic_load(&a.is_locked, memory_order::relaxed))
                std::this_thread::yield();
}

bool has_pending_extent(const arena& a)
{
    return atomic_load(&a.first_pending_extent, memory_order::relaxed) != no_pending_extent;
}

// Unlike unlock_arena(), never decommits free extents.
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void unlock_arena_without_decommitting(arena& a)
{
    if constexpr (ThreadModel == thread_model::multi_threaded)
        do
        {
            while (has_pending_extent(a))
                free_pending_extents<DecommitPolicy>(a);
            atomic_store(&a.is_locked, 0u, memory_order::release);
        }
        // A thread that found the lock held may have pushed an extent since the loop above ended.
        while (has_pending_extent(a) && try_lock_arena(a));
}

// Page ranges for one virtual_memory::decommit_lazily() call. Their extents stay unlisted until flush().
struct lazy_decommit_batch
{
    virtual_memory::page_range ranges[64];
    u32 num_ranges = 0;

    void add(virtual_memory& memory, usize offset, usize bytes);
    void flush(virtual_memory& memory);
};

void lazy_decommit_batch::add(virtual_memory& memory, usize offset, usize bytes)
{
    if (num_ranges == array_size(ranges))
        flush(memory);
    ranges[num_ranges++] = {offset, bytes};
}

void lazy_decommit_batch::flush(virtual_memory& memory)
{
    memory.decommit_lazily({ranges, num_ranges});
    num_ranges = 0;
}

// Returns true when it decommitted a page that must be committed again before use,
// which with is_lazy holds only for Windows large pages.
template<thread_model ThreadModel>
bool decommit_free_extent_pages(arena& a, usize begin, usize end, bool is_lazy, lazy_decommit_batch& batch)
{
    bool has_decommitted_pages = !is_lazy;
    const usize base_offset = (usize)(a.base - a.memory.data());
    const usize end_below_superpages =
        a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages ? end : a.bytes_until_superpages;
    if (begin < end_below_superpages)
    {
        if (is_lazy)
            batch.add(a.memory, base_offset + begin, end_below_superpages - begin);
        else
            a.memory.decommit(base_offset + begin, end_below_superpages - begin);
    }
    // Under Linux THP, decommitting part of a 2 MiB page would split it.
    if (end > end_below_superpages)
    {
        const usize start = begin < a.bytes_until_superpages ? a.bytes_until_superpages : begin;
        const u32 first = (u32)(round_up(start - a.bytes_until_superpages, superpage_bytes)
                                 / superpage_bytes);
        const u32 last = (u32)((end - a.bytes_until_superpages) / superpage_bytes);
        u32 first_superpage_in_run = last;
        const auto decommit_run_lazily = [&](u32 end_superpage) {
            if (first_superpage_in_run < end_superpage)
                batch.add(a.memory,
                          base_offset + a.bytes_until_superpages + (usize)first_superpage_in_run * superpage_bytes,
                          (usize)(end_superpage - first_superpage_in_run) * superpage_bytes);
            first_superpage_in_run = last;
        };
        for (u32 i = first; i < last; i++)
            if (!is_superpage_committed<ThreadModel>(a, i))
                decommit_run_lazily(i);
            else
            {
                char* const p = a.base + a.bytes_until_superpages + (usize)i * superpage_bytes;
                const u64 bit = u64{1} << (i % 64);
#ifdef _WIN32
                // Large pages stay resident, so MEM_RESET can't free them.
                const bool is_large_page =
                    atomic_load(&a.large_page_superpage_bitmap[i / 64], memory_order::relaxed) & bit;
#else
                constexpr bool is_large_page = false;
#endif
                if (is_lazy && !is_large_page)
                {
                    // Its bit stays set, since it needn't be committed again.
                    if (first_superpage_in_run == last)
                        first_superpage_in_run = i;
#ifdef _WIN32
                    // Superpages are separate allocations, and MEM_RESET isn't documented to span allocations.
                    decommit_run_lazily(i + 1);
#endif
                    continue;
                }
                decommit_run_lazily(i);
#ifdef _WIN32
                if (!VirtualFree(p, superpage_bytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
                    abort_with_win32_error("decommit superpage", superpage_bytes);
                if constexpr (ThreadModel == thread_model::single_threaded)
                    a.large_page_superpage_bitmap[i / 64] &= ~bit;
                else
                    atomic_fetch_and(&a.large_page_superpage_bitmap[i / 64], ~bit, memory_order::relaxed);
#else
                a.memory.decommit((usize)(p - a.memory.data()), superpage_bytes);
#endif
                if constexpr (ThreadModel == thread_model::single_threaded)
                {
                    fm_assert(a.committed_superpage_bitmap[i / 64] & bit);
                    a.committed_superpage_bitmap[i / 64] &= ~bit;
                }
                else
                {
                    const u64 old_word = atomic_fetch_and(&a.committed_superpage_bitmap[i / 64], ~bit,
                                                          memory_order::relaxed);
                    fm_assert(old_word & bit);
                }
                has_decommitted_pages = true;
            }
        decommit_run_lazily(last);
    }
#if !defined _WIN32 && fm_ASAN
    __asan_poison_memory_region(a.base + begin, end - begin);
#endif
    return has_decommitted_pages;
}

// Returns whether decommit_free_extent_pages(a, begin, end) would decommit a page. Under the arena lock the
// free extent stays listed, and no thread commits or decommits a listed extent's whole 2 MiB pages.
template<thread_model ThreadModel>
bool has_decommittable_page(const arena& a, usize begin, usize end)
{
    if (end <= begin)
        return false;
    else if (a.bytes_until_superpages == no_superpages || begin < a.bytes_until_superpages)
        return true;
    else
    {
        const u32 first = (u32)(round_up(begin - a.bytes_until_superpages, superpage_bytes) / superpage_bytes);
        const u32 last = (u32)((end - a.bytes_until_superpages) / superpage_bytes);
        for (u32 i = first; i < last; i = (i / 64 + 1) * 64)
        {
            u64 range_mask = ~u64{0} << (i % 64);
            if (i / 64 == last / 64)
                range_mask &= (u64{1} << (last % 64)) - 1;
            const u64 word = ThreadModel == thread_model::single_threaded
                             ? a.committed_superpage_bitmap[i / 64]
                             : atomic_load(&a.committed_superpage_bitmap[i / 64], memory_order::acquire);
            if (word & range_mask)
                return true;
        }
        return false;
    }
}

#ifndef FM_NO_DEBUG3
template<decommit_policy DecommitPolicy>
void assert_decommit_worklist_matches_free_lists(const arena& a)
{
    u32 num_on_decommit_worklist = 0;
    u64 decommittable_bytes = 0;
    for (u32 fl = 0; fl < arena::num_first_level_indexes; fl++)
        for (u32 lists = a.free_extent_lists.second_level_bitmaps[fl]; lists; lists &= lists - 1)
            for (u32 start = a.free_extent_lists.first_extents[fl * arena::num_free_lists_per_first_level_index +
                                                               (u32)std::countr_zero(lists)];
                 start != no_free_extent; )
            {
                const auto h = load_free_extent_header(a, start);
                const bool is_decommittable =
                    is_free_extent_decommittable<DecommitPolicy>(a, start, start + h.size, h.state);
                num_on_decommit_worklist += is_on_decommit_worklist<DecommitPolicy>(a, h.state, is_decommittable);
                if (is_decommittable)
                    decommittable_bytes += committed_free_extent_bytes(h.size, h.state);
                start = h.next;
            }
    if (has_designated_victim(a))
    {
        const u32 start = a.designated_victim_start, end = a.designated_victim_end;
        const usize first = (usize)start * 16, last = (usize)end * 16;
        const auto state = std::bit_cast<free_extent_state>(a.designated_victim_state);
        assert_extent_boundary_entries(a, first, last, free_extent_entry);
        fm_assert(!start || slab_index(load_pagemap_entry(a, (u32)((first - 1) / bytes_per_pagemap_entry)))
                            != arena::free_extent_marker);
        fm_assert(end == a.bump_offset ||
                  slab_index(load_pagemap_entry(a, (u32)((last + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry)))
                  != arena::free_extent_marker);
        if (is_free_extent_decommittable<DecommitPolicy>(a, start, end, state))
            decommittable_bytes += committed_free_extent_bytes(end - start, state);
    }
    fm_assert(decommittable_bytes == a.decommittable_free_extent_bytes);
    u32 num_linked_extents = 0, prev_end = no_free_extent;
    for (u32 end = a.decommit_worklist_head; end != no_free_extent; num_linked_extents++)
    {
        const auto f = load_free_extent_footer(a, end);
        const auto h = load_free_extent_header(a, f.start);
        const u32 unit = (u32)(((usize)f.start * 16 + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
        fm_assert(num_linked_extents < num_on_decommit_worklist);
        fm_assert(f.prev_end == prev_end && f.start + h.size == end);
        const bool is_decommittable = is_free_extent_decommittable<DecommitPolicy>(a, f.start, end, h.state);
        fm_assert(is_on_decommit_worklist<DecommitPolicy>(a, h.state, is_decommittable) &&
                  slab_index(load_pagemap_entry(a, unit)) == arena::free_extent_marker);
        prev_end = end;
        end = f.next_end;
    }
    fm_assert(num_linked_extents == num_on_decommit_worklist && prev_end == a.decommit_worklist_tail);
}
#endif

// Free extents an automatic pass is decommitting count as allocated.
u64 allocated_extent_bytes(const arena& a)
{
    return (u64)a.bump_offset * 16 - a.free_extent_bytes - a.uncoalesced_array_extent_bytes;
}

// bump_offset is a u32 count of 16-byte units, so allocated_extent_bytes() times a numerator fits a u64.
static_assert(std::bit_width(u64{(u32)-1} * 16) + std::bit_width(fixed_point_fraction::denominator) <= 64);

u64 committed_free_byte_high_watermark(const arena& a)
{
    const u64 bytes = allocated_extent_bytes(a) * a.committed_free_byte_high_watermark_fraction.numerator
                      / fixed_point_fraction::denominator;
    return bytes > a.min_committed_free_byte_high_watermark ? bytes : a.min_committed_free_byte_high_watermark;
}

u64 committed_free_byte_low_watermark(const arena& a)
{
    const u64 bytes = allocated_extent_bytes(a) * a.committed_free_byte_low_watermark_fraction.numerator
                      / fixed_point_fraction::denominator;
    const u64 high_watermark = committed_free_byte_high_watermark(a);
    return bytes < high_watermark ? bytes : high_watermark;
}

// With is_forced, recently freed and small extents are decommitted too, and none lazily.
// The caller holds the lock, which is released during the system calls.
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void decommit_extents_on_free_lists(arena& a, bool is_forced)
{
    // Passes visit only listed extents.
    relist_designated_victim<DecommitPolicy>(a);
    // A delayed pass wouldn't decommit arrays freed since the last one, so they stay for exact-size reuse.
    coalesce_array_extents<DecommitPolicy>(a, is_forced || !a.decommit_delay_in_passes);
    // coalesce_array_extents() reads the parity from before this pass.
    a.num_automatic_decommit_passes += !is_forced;
    const usize page = virtual_memory::page_size();
    const bool is_lazy = !is_forced && a.is_free_extent_decommitted_lazily &&
                         virtual_memory::is_lazy_decommit_supported();
    u32 first_unlisted = no_free_extent;
    const auto visit_free_extent = [&](u32 first, free_extent_header h) {
        const u32 end_offset = first + h.size;
        const usize start = (usize)first * 16, end = (usize)end_offset * 16;
        const bool was_decommittable = is_free_extent_decommittable<DecommitPolicy>(a, first, end_offset, h.state);
        const bool was_on_decommit_worklist =
            is_on_decommit_worklist<DecommitPolicy>(a, h.state, was_decommittable);
        if (h.state.num_decommit_passes_since_freed < a.decommit_delay_in_passes && !is_forced)
        {
            h.state.num_decommit_passes_since_freed++;
            store_free_extent_header(a, first, h);
            if (!is_on_decommit_worklist<DecommitPolicy>(a, h.state, was_decommittable))
                remove_from_decommit_worklist(a, end_offset);
        }
        else if ((h.state.num_committed_pagemap_units || is_forced && h.state.has_lazily_decommitted_pages) &&
                 (is_forced || (u64)h.size * 16 >= a.min_decommitted_extent_bytes &&
                               !is_free_extent_kept_committed(a, end)))
        {
            if (has_decommittable_page<ThreadModel>(a, round_up(start + 16, page), (end - 16) & ~(page - 1)))
            {
                remove_from_free_list<DecommitPolicy>(a, first);
                mark_unlisted_free_extent(a, start, end, arena::extent_decommit_marker);
                h.next = first_unlisted;
                first_unlisted = first;
                a.num_extents_decommitted++;
                a.num_extents_being_decommitted_forcibly += is_forced;
            }
            else
            {
                const u64 committed_bytes = committed_free_extent_bytes(h.size, h.state);
                h.state.num_committed_pagemap_units = 0;
                h.state.num_decommit_passes_since_freed = num_counted_decommit_passes(a);
                h.state.has_lazily_decommitted_pages = false;
                if (was_on_decommit_worklist)
                    remove_from_decommit_worklist(a, end_offset);
                if (was_decommittable)
                    a.decommittable_free_extent_bytes -= committed_bytes;
            }
            store_free_extent_header(a, first, h);
        }
    };
    if (is_forced)
        for (u32 fl = 0; fl < arena::num_first_level_indexes; fl++)
            for (u32 lists = a.free_extent_lists.second_level_bitmaps[fl]; lists; lists &= lists - 1)
                for (u32 first = a.free_extent_lists.first_extents[fl * arena::num_free_lists_per_first_level_index +
                                                                   (u32)std::countr_zero(lists)];
                     first != no_free_extent; )
                {
                    const auto h = load_free_extent_header(a, first);
                    const u32 next = h.next;
                    visit_free_extent(first, h);
                    first = next;
                }
    else if constexpr (DecommitPolicy == decommit_policy::committed_free_byte_watermarks)
    {
        const u64 low_watermark = committed_free_byte_low_watermark(a);
        // Arrays the pass kept on uncoalesced lists stay committed, so older free extents get decommitted instead.
        for (u32 end_offset = a.decommit_worklist_tail; end_offset != no_free_extent &&
             a.decommittable_free_extent_bytes + a.uncoalesced_array_extent_bytes > low_watermark; )
        {
            const free_extent_footer f = load_free_extent_footer(a, end_offset);
            end_offset = f.prev_end;
            visit_free_extent(f.start, load_free_extent_header(a, f.start));
        }
    }
    else
        for (u32 end_offset = a.decommit_worklist_head; end_offset != no_free_extent; )
        {
            const free_extent_footer f = load_free_extent_footer(a, end_offset);
            end_offset = f.next_end;
            visit_free_extent(f.start, load_free_extent_header(a, f.start));
        }
    a.net_bytes_freed_since_decommitting = 0;
    if (first_unlisted == no_free_extent)
        return;
    unlock_arena_without_decommitting<ThreadModel, DecommitPolicy>(a);
#ifndef FM_NO_DEBUG3
    if (a.decommit_test_hook)
        a.decommit_test_hook(a.resource);
#endif
    lazy_decommit_batch batch;
    for (u32 first = first_unlisted; first != no_free_extent; )
    {
        auto h = load_free_extent_header(a, first);
        const usize start = (usize)first * 16, end = start + (usize)h.size * 16;
        if (decommit_free_extent_pages<ThreadModel>(a, round_up(start + 16, page), (end - 16) & ~(page - 1),
                                                    is_lazy, batch))
        {
            h.state.has_decommitted_pages = true;
            store_free_extent_header(a, first, h);
        }
        first = h.next;
    }
    batch.flush(a.memory);
    lock_arena<ThreadModel>(a);
    for (u32 first = first_unlisted; first != no_free_extent; )
    {
        const auto h = load_free_extent_header(a, first);
        const usize start = (usize)first * 16, end = start + (usize)h.size * 16;
        free_extent_state state{.has_decommitted_pages = h.state.has_decommitted_pages,
                                .has_lazily_decommitted_pages = is_lazy};
        state.num_decommit_passes_since_freed = num_counted_decommit_passes(a);
        relist_free_extent<DecommitPolicy>(a, start, end, arena::extent_decommit_marker, state);
        a.num_extents_being_decommitted_forcibly -= is_forced;
        first = h.next;
    }
}

template<decommit_policy DecommitPolicy>
bool is_automatic_decommit_pass_due(const arena& a)
{
    switch (DecommitPolicy)
    {
    case decommit_policy::none:
        return false;
    case decommit_policy::freed_byte_threshold:
        return a.net_bytes_freed_since_decommitting >= a.freed_byte_decommit_threshold &&
               a.free_extent_bytes + a.uncoalesced_array_extent_bytes >= a.freed_byte_decommit_threshold;
    case decommit_policy::committed_free_byte_watermarks:
        return a.net_bytes_freed_since_decommitting >= a.freed_byte_decommit_threshold &&
               a.decommittable_free_extent_bytes + a.uncoalesced_array_extent_bytes >
               committed_free_byte_high_watermark(a);
    }
    fm_assert(false);
}

template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void maybe_decommit_free_extents(arena& a)
{
    if (is_automatic_decommit_pass_due<DecommitPolicy>(a))
    {
        decommit_extents_on_free_lists<ThreadModel, DecommitPolicy>(a, false);
#ifndef FM_NO_DEBUG3
        assert_decommit_worklist_matches_free_lists<DecommitPolicy>(a);
#endif
    }
}

// allocate_extent() waits for the lock, so other threads run out of extents to free and the inner loop ends.
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void unlock_arena(arena& a)
{
    if constexpr (ThreadModel == thread_model::multi_threaded)
        do
        {
            // unlock_arena_without_decommitting() may have freed pending extents since the caller took the lock.
            maybe_decommit_free_extents<ThreadModel, DecommitPolicy>(a);
            while (has_pending_extent(a))
            {
                free_pending_extents<DecommitPolicy>(a);
                maybe_decommit_free_extents<ThreadModel, DecommitPolicy>(a);
            }
            atomic_store(&a.is_locked, 0u, memory_order::release);
        }
        while (has_pending_extent(a) && try_lock_arena(a));
}

// entry is the pagemap entry of first_unit_starting_in_extent(first).
void assert_extent_allocated([[maybe_unused]] const arena& a, [[maybe_unused]] u32 first, u32 entry, u32 slab,
                             [[maybe_unused]] u32 array_bytes)
{
#ifdef FM_NO_DEBUG3
    fm_assert(slab_index(entry) == slab);
#else
    fm_assert(slab_index(entry) == slab || slab == arena::array_extent_marker &&
                                           slab_index(entry) == arena::array_extent_size_high_bit_marker);
    if (slab == arena::array_extent_marker)
        fm_assert(array_extent_bytes(a, first_unit_starting_in_extent(first), slab_index(entry)) == array_bytes);
#endif
}

// Leaves the extent for the thread that holds the arena's lock to free, or frees it when no thread does anymore.
template<decommit_policy DecommitPolicy>
[[fm_noinline]] void push_pending_extent(arena& a, u32 first, u32 bytes, u32 slab, u32 array_bytes)
{
    const u32 unit = first_unit_starting_in_extent(first);
    // Arrays hold more than two units, so no extent begins inside this one and the entry's low bits are 0.
    const u32 entry = slab == arena::array_extent_marker
                      ? atomic_exchange(&a.pagemap[unit], pending_array_extent_entry, memory_order::relaxed)
                      : load_pagemap_entry(a, unit);
    assert_extent_allocated(a, first, entry, slab, array_bytes);
    char* const p = a.base + (usize)first * 16;
#if fm_ASAN
    __asan_poison_memory_region(p, bytes);
#endif
    u32 next = atomic_load(&a.first_pending_extent, memory_order::relaxed);
    do
        store_into_free_extent(p, pending_extent_header{next, bytes});
    while (!atomic_compare_exchange_weak(&a.first_pending_extent, next, first, memory_order::release));
    // A thread unlocking the arena can miss this push while is_locked still reads 1 here. The extent then stays
    // listed until the next unlock. Pools lock the arena only to create or give back a slab.
    if (!atomic_load(&a.is_locked, memory_order::relaxed) && try_lock_arena(a))
    {
        if (slab == arena::array_extent_marker)
            unlock_arena<thread_model::multi_threaded, DecommitPolicy>(a);
        else
            unlock_arena_without_decommitting<thread_model::multi_threaded, DecommitPolicy>(a);
    }
}

template<typename F>
decltype(auto) dispatch_on_decommit_policy(const arena& a, F&& f)
{
    switch (a.decommit_policy)
    {
    case decommit_policy::none:
        return f.template operator()<decommit_policy::none>();
    case decommit_policy::freed_byte_threshold:
        return f.template operator()<decommit_policy::freed_byte_threshold>();
    case decommit_policy::committed_free_byte_watermarks:
        return f.template operator()<decommit_policy::committed_free_byte_watermarks>();
    }
    fm_assert(false);
}

} // namespace

arena::~arena() noexcept
{
#if fm_ASAN
    // ASan on Windows doesn't intercept VirtualFree, so the slabs would stay poisoned after the release.
    if (base)
        __asan_unpoison_memory_region(base, (usize)bump_offset * 16);
#endif
#if fm_LSAN
    if (base)
        __lsan_unregister_root_region(memory.data(), memory.size());
#endif
#ifdef _WIN32
    // memory releases only the allocation at its start.
    if (base && bytes_until_superpages != no_superpages)
        for (u32 i = 0; i <= num_committed_superpages; i++)
        {
            char* const p = base + bytes_until_superpages + (usize)i * superpage_bytes;
            const usize bytes = i < num_committed_superpages ? superpage_bytes
                                                             : (usize)(memory.data() + memory.size() - p);
            if (p != memory.data() && !VirtualFree(p, 0, MEM_RELEASE))
                abort_with_win32_error("release", bytes);
        }
#endif
}

void reserve_arena_addr_range(arena& a)
{
    if (atomic_load(&a.reservation_state, memory_order::acquire) == 2)
        return;
    u32 expected = 0;
    if (!atomic_compare_exchange(&a.reservation_state, expected, 1u, memory_order::acquire))
    {
        while (atomic_load(&a.reservation_state, memory_order::acquire) != 2)
            std::this_thread::yield();
    }
    else
    {
        fm_assert(!a.base);
        if (is_valgrind() && a.arena_reservation_bytes > usize{256} << 20)
            a.arena_reservation_bytes = usize{256} << 20;
        const usize max_offset = a.arena_reservation_bytes / 16;
        // An extent ending at no_free_extent would end the decommit worklist early.
        a.max_bump_offset = max_offset < no_free_extent ? (u32)max_offset : no_free_extent - 1;
        const usize usable_bytes = (usize)a.max_bump_offset * 16;
        const u64 boundary_offset = a.bytes_until_superpages == no_superpages ? 0 : a.bytes_until_superpages;
        usize bytes_from_base = a.arena_reservation_bytes;
        if (a.bytes_until_superpages != no_superpages && a.bytes_until_superpages < usable_bytes)
            bytes_from_base = a.bytes_until_superpages
                              + round_up(usable_bytes - a.bytes_until_superpages, superpage_bytes);
        else
            a.bytes_until_superpages = no_superpages;
        if (a.bytes_until_superpages != no_superpages && !superpages_enabled())
            a.bytes_until_superpages = no_superpages;
        const usize reservation_bytes = bytes_from_base + superpage_bytes;

#ifdef _WIN32
        if (a.bytes_until_superpages != no_superpages)
        {
            auto* const data = (char*)find_VirtualAlloc2()(nullptr, nullptr, reservation_bytes,
                                                             MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS,
                                                             nullptr, 0);
            if (!data)
                abort_with_win32_error("placeholder reservation", reservation_bytes);
            a.memory = virtual_memory{data, reservation_bytes};
        }
        else
            a.memory.reserve(reservation_bytes);
#else
        a.memory.reserve(reservation_bytes);
#endif
        const u64 data = (uptr)a.memory.data();
        a.base = a.memory.data()
                 + (superpage_bytes - (data + boundary_offset) % superpage_bytes) % superpage_bytes;
#if fm_LSAN
        // LeakSanitizer doesn't scan mmap'd memory, which may hold the only pointer to a heap block.
        __lsan_register_root_region(a.memory.data(), a.memory.size());
#endif
#if defined __linux__ && defined MADV_NOHUGEPAGE
        const usize bytes_below_superpages = a.bytes_until_superpages == no_superpages
                                             ? reservation_bytes
                                             : (usize)(a.base + a.bytes_until_superpages - a.memory.data());
        (void)madvise(a.memory.data(), bytes_below_superpages, MADV_NOHUGEPAGE);
#endif
#ifdef _WIN32
        if (a.bytes_until_superpages != no_superpages)
        {
            const usize bytes_below_superpages = (usize)(a.base + a.bytes_until_superpages - a.memory.data());
            if (bytes_below_superpages > 0)
            {
                if (!VirtualFree(a.memory.data(), bytes_below_superpages, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
                    abort_with_win32_error("placeholder split", bytes_below_superpages);
                if (!find_VirtualAlloc2()(nullptr, a.memory.data(), bytes_below_superpages,
                                           MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0))
                    abort_with_win32_error("reservation", bytes_below_superpages);
            }
        }
#endif
        const usize page = virtual_memory::page_size();
        const usize pagemap_bytes = round_up(a.arena_reservation_bytes / arena::bytes_per_pagemap_entry
                                             * sizeof(u32), page);
        const usize num_superpages = a.bytes_until_superpages == no_superpages ? 0
                                      : (bytes_from_base - a.bytes_until_superpages) / superpage_bytes;
        const usize bitmap_bytes = a.bytes_until_superpages == no_superpages ? 0
                                    : round_up((num_superpages + 63) / 64 * sizeof(u64), page);
#ifdef _WIN32
        constexpr usize num_superpage_bitmaps = 2;
#else
        constexpr usize num_superpage_bitmaps = 1;
#endif
        a.pagemap_memory.reserve(pagemap_bytes + bitmap_bytes * num_superpage_bitmaps);
        a.pagemap = reinterpret_cast<u32*>(a.pagemap_memory.data());
        if (bitmap_bytes)
        {
            a.pagemap_memory.commit(pagemap_bytes, bitmap_bytes * num_superpage_bitmaps);
            a.committed_superpage_bitmap = start_lifetime_as_array<u64>(a.pagemap_memory.data() + pagemap_bytes,
                                                                         bitmap_bytes / sizeof(u64));
#ifdef _WIN32
            a.large_page_superpage_bitmap = start_lifetime_as_array<u64>(
                a.pagemap_memory.data() + pagemap_bytes + bitmap_bytes, bitmap_bytes / sizeof(u64));
#endif
        }
        atomic_store(&a.reservation_state, 2u, memory_order::release);
    }
}

template<thread_model ThreadModel, decommit_policy DecommitPolicy>
u32 allocate_extent(arena& a, u32 bytes, u32 alignment, u32 slab, u32 array_bytes)
{
    fm_debug3_assert(a.thread_model == ThreadModel && a.decommit_policy == DecommitPolicy);
    if (atomic_load(&a.reservation_state, memory_order::acquire) != 2) [[unlikely]]
        reserve_arena_addr_range(a);
    lock_arena<ThreadModel>(a);
    maybe_decommit_free_extents<ThreadModel, DecommitPolicy>(a);
    u32 uncoalesced_array_extent_offset = (u32)-1;
    if (slab == arena::array_extent_marker)
    {
        atomic_store(&a.num_allocated_array_extents, a.num_allocated_array_extents + 1, memory_order::relaxed);
        uncoalesced_array_extent_offset =
            take_uncoalesced_array_extent(a, bytes, alignment, array_bytes);
    }
    if (uncoalesced_array_extent_offset != (u32)-1)
    {
        unlock_arena<ThreadModel, DecommitPolicy>(a);
        return uncoalesced_array_extent_offset;
    }
    else
    {
        if (a.uncoalesced_array_extent_bytes >= a.uncoalesced_byte_coalesce_threshold)
            coalesce_array_extents<DecommitPolicy>(a, true);
        bool is_every_pool_checked = false, has_waited_for_held_locks = false, is_reservation_used_up = false;
search_free_lists:
        extent_bounds f;
        // take_fitting_free_extent() is inlined here, its only call site. Its result returned through memory
        // fails store-to-load forwarding.
        for (bool has_given_back_empty_slabs = false;;)
        {
            f = take_fitting_free_extent<DecommitPolicy>(a, bytes, alignment);
            if (f.end)
                break;
            else if (a.num_uncoalesced_array_extents)
                coalesce_array_extents<DecommitPolicy>(a, true, bytes, alignment);
            else if (!has_given_back_empty_slabs &&
                     atomic_load(&a.first_pool_needing_empty_slab_check, memory_order::relaxed) != (u32)-1 &&
                     (is_reservation_used_up || atomic_load(&a.emptied_slab_bytes, memory_order::relaxed) >
                                                    a.emptied_slab_byte_reclaim_threshold))
            {
                const auto give_back_empty_slabs = a.give_back_empty_slabs;
                void* const resource = a.resource;
                unlock_arena<ThreadModel, DecommitPolicy>(a);
                give_back_empty_slabs(resource);
                lock_arena<ThreadModel>(a);
                has_given_back_empty_slabs = true;
            }
            else
            {
                // The bump path below starts at a free extent ending at bump_offset. That extent may hold the
                // bytes, since take_fitting_free_extent() can skip one that does.
                f = take_last_extent_if_free<DecommitPolicy>(a);
                break;
            }
        }
allocate_from_free_extent:
        if (f.end && round_up(f.start, alignment) + bytes <= f.end)
        {
            const usize first = round_up(f.start, alignment), last = first + bytes;
            const usize start = first - f.start >= bytes_per_pagemap_entry ? first : f.start;
            const usize end = f.end - last >= bytes_per_pagemap_entry ? last : f.end;
            if (!f.state.has_decommitted_pages && f.state.num_decommit_passes_since_freed == 0)
                subtract_from_net_bytes_freed(a, end - start);
            write_extent_pagemap_entries(a, start, end, slab);
            // The remainders' boundary units lay inside f, where entries may be stale.
            if (start > f.start)
                store_extent_boundary_entries(a, f.start, start, free_extent_entry);
            if (end < f.end)
                store_extent_boundary_entries(a, end, f.end, free_extent_entry);
#ifndef FM_NO_DEBUG3
            if (slab == arena::array_extent_marker)
                store_array_extent_size(a, (u32)(first / 16), array_bytes);
#endif
            if (!f.state.has_decommitted_pages)
            {
                if (start > f.start)
                    insert_into_free_list<DecommitPolicy>(a, (u32)(f.start / 16), (u32)(start / 16),
                                          remainder_state(f.state, start - f.start));
                // Replacing the victim would relist it, writing its first and last 16 bytes
                // after they have gone cold.
                if (end < f.end && has_designated_victim(a))
                    insert_into_free_list<DecommitPolicy>(a, (u32)(end / 16), (u32)(f.end / 16),
                                                          remainder_state(f.state, f.end - end));
                else if (end < f.end)
                    make_designated_victim<DecommitPolicy>(a, end, f.end, remainder_state(f.state, f.end - end));
            }
            else
            {
                // A remainder's header or last 16 bytes may lie in a decommitted page.
                if (start > f.start)
                    mark_unlisted_free_extent(a, f.start, start, arena::extent_commit_marker);
                if (end < f.end)
                    mark_unlisted_free_extent(a, end, f.end, arena::extent_commit_marker);
                unlock_arena_without_decommitting<ThreadModel, DecommitPolicy>(a);
                recommit_arena_bytes<ThreadModel>(a, start > f.start ? start - 16 : start,
                                                  end < f.end ? end + 16 : end);
                lock_arena<ThreadModel>(a);
                if (start > f.start)
                    relist_free_extent<DecommitPolicy>(a, f.start, start, arena::extent_commit_marker,
                                       remainder_state(f.state, start - f.start));
                if (end < f.end)
                    relist_free_extent<DecommitPolicy>(a, end, f.end, arena::extent_commit_marker,
                                       remainder_state(f.state, f.end - end));
            }
            unlock_arena<ThreadModel, DecommitPolicy>(a);
            return (u32)(first / 16);
        }
        else
        {
            const usize bump = (usize)a.bump_offset * 16;
            const usize start = f.end ? f.start : bump;
            const usize first = round_up(start, alignment);
            const usize end = first + bytes;
            if (end > (usize)a.max_bump_offset * 16) [[unlikely]]
            {
                if (f.end)
                    insert_into_free_list<DecommitPolicy>(a, (u32)(f.start / 16), (u32)(f.end / 16), f.state);
                relist_designated_victim<DecommitPolicy>(a);
                // The bounded lookup can miss fitting extents,
                // so search all lists before the arena runs out of space.
                f = take_fitting_free_extent_from_all_lists<DecommitPolicy>(a, bytes, alignment);
                if (f.end)
                    goto allocate_from_free_extent;
                // Once the reservation is used up, pools give back their emptied slabs below the threshold too.
                if (!is_reservation_used_up)
                {
                    is_reservation_used_up = true;
                    if (atomic_load(&a.first_pool_needing_empty_slab_check, memory_order::relaxed) != (u32)-1)
                        goto search_free_lists;
                }
                if (!a.num_unlisted_free_extents)
                {
                    if (has_waited_for_held_locks || !a.give_back_empty_slabs_of_all_pools)
                    {
                        // Extents freed while this thread holds the lock stay on the pending list.
                        if (has_pending_extent(a))
                        {
                            free_pending_extents<DecommitPolicy>(a);
                            goto search_free_lists;
                        }
                        // The last search left pools whose lock was held on this list, maybe with an empty slab.
                        else if (atomic_load(&a.first_pool_needing_empty_slab_check, memory_order::relaxed) ==
                                 (u32)-1)
                            fm_abort("slab::memory_resource: %zu-byte reservation used up",
                                     a.arena_reservation_bytes);
                    }
                    // A pool off first_pool_needing_empty_slab_check's list can hold an empty slab.
                    // Only the calls after the first wait for pool locks that other threads hold.
                    const auto give_back_empty_slabs_of_all_pools = a.give_back_empty_slabs_of_all_pools;
                    void* const resource = a.resource;
                    unlock_arena<ThreadModel, DecommitPolicy>(a);
                    give_back_empty_slabs_of_all_pools(resource, is_every_pool_checked);
                    lock_arena<ThreadModel>(a);
                    has_waited_for_held_locks = is_every_pool_checked;
                    is_every_pool_checked = true;
                    goto search_free_lists;
                }
                unlock_arena_without_decommitting<ThreadModel, DecommitPolicy>(a);
                std::this_thread::yield();
                lock_arena<ThreadModel>(a);
                goto search_free_lists;
            }
            const u32 first_superpage = a.num_superpage_commits_started;
            const u32 num_superpages = a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages
                                       ? 0 : (u32)(round_up(end - a.bytes_until_superpages, superpage_bytes)
                                                   / superpage_bytes);
            if (first_superpage < num_superpages)
            {
#ifdef _WIN32
                // Splitting a range that is already a whole placeholder fails, so splits run in address order.
                for (u32 i = first_superpage; i < num_superpages; i++)
                {
                    char* const p = a.base + a.bytes_until_superpages + (usize)i * superpage_bytes;
                    if (!VirtualFree(p, superpage_bytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
                        abort_with_win32_error("placeholder split", superpage_bytes);
                }
#endif
                a.num_superpage_commits_started = num_superpages;
            }

            // The pagemap entries below bump are committed, though start may lie below it.
            const u32 first_unit = (u32)((bump + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
            const u32 end_unit = (u32)((end + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
            const usize page = virtual_memory::page_size();
            const usize commit_begin = round_up((usize)first_unit * sizeof(u32), page);
            const usize commit_end = round_up((usize)end_unit * sizeof(u32), page);
            if (commit_begin < commit_end)
            {
                a.pagemap_memory.commit(commit_begin, commit_end - commit_begin);
                (void)start_lifetime_as_array<u32>(a.pagemap_memory.data() + commit_begin,
                                                   (commit_end - commit_begin) / sizeof(u32));
            }
            // A free extent's header can't be written before its commit,
            // so the bytes before first stay in use until then.
            const bool has_free_front = first - start >= bytes_per_pagemap_entry;
            // Alignment can put first past f.end, and then the allocation reuses none of f.
            const usize allocated_start = has_free_front ? first : start;
            if (allocated_start < f.end && !f.state.has_decommitted_pages &&
                f.state.num_decommit_passes_since_freed == 0)
                subtract_from_net_bytes_freed(a, f.end - allocated_start);
            if (has_free_front)
            {
                write_extent_pagemap_entries(a, start, first, arena::extent_commit_marker);
                a.num_unlisted_free_extents++;
            }
            write_extent_pagemap_entries(a, allocated_start, end, slab);
#if fm_ASAN
            if (!has_free_front)
                __asan_poison_memory_region(a.base + start, first - start);
#endif
            atomic_store(&a.bump_offset, (u32)(end / 16), memory_order::relaxed);
#ifndef FM_NO_DEBUG3
            if (slab == arena::array_extent_marker)
                store_array_extent_size(a, (u32)(first / 16), array_bytes);
#endif
            if (has_free_front)
                unlock_arena_without_decommitting<ThreadModel, DecommitPolicy>(a);
            else
                unlock_arena<ThreadModel, DecommitPolicy>(a);
            if (f.state.has_decommitted_pages)
                recommit_arena_bytes<ThreadModel>(a, f.start, bump);
            // Another thread may still be committing the 2 MiB page holding bump.
            if (a.bytes_until_superpages != no_superpages && bump > a.bytes_until_superpages &&
                (bump - a.bytes_until_superpages) % superpage_bytes)
                if (const u32 i = (u32)((bump - a.bytes_until_superpages) / superpage_bytes); i < first_superpage)
                    while (!is_superpage_committed<ThreadModel>(a, i))
                        std::this_thread::yield();
            commit_arena_bytes<ThreadModel>(a, bump, end, first_superpage, num_superpages);
            if (has_free_front)
            {
                lock_arena<ThreadModel>(a);
                a.num_unlisted_free_extents--;
                put_extent_on_free_list<DecommitPolicy>(a, start, first);
                unlock_arena<ThreadModel, DecommitPolicy>(a);
            }
            return (u32)(first / 16);
        }
    }
}

template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void deallocate_extent(arena& a, u32 first, u32 bytes, u32 slab, [[maybe_unused]] u32 array_bytes)
{
    fm_debug3_assert(a.thread_model == ThreadModel && a.decommit_policy == DecommitPolicy);
    const u32 bump_offset = atomic_load(&a.bump_offset, memory_order::relaxed);
    fm_assert(first <= bump_offset && bytes <= (usize)(bump_offset - first) * 16);
    if constexpr (ThreadModel == thread_model::multi_threaded)
    {
        // The next thread to take the lock waits until the header written there reaches the cache.
        __builtin_prefetch(a.base + (usize)first * 16, 1);
        if (!try_lock_arena(a))
            return push_pending_extent<DecommitPolicy>(a, first, bytes, slab, array_bytes);
    }
    const u32 entry = load_pagemap_entry(a, first_unit_starting_in_extent(first));
    assert_extent_allocated(a, first, entry, slab, array_bytes);
    deallocate_extent_under_lock<DecommitPolicy>(a, first, bytes, slab == arena::array_extent_marker);
    if constexpr (ThreadModel == thread_model::single_threaded)
        maybe_decommit_free_extents<ThreadModel, DecommitPolicy>(a);
    else if (slab == arena::array_extent_marker)
        unlock_arena<ThreadModel, DecommitPolicy>(a);
    else
        unlock_arena_without_decommitting<ThreadModel, DecommitPolicy>(a);
}

template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void decommit_free_extents_if_due(arena& a)
{
    fm_debug3_assert(a.thread_model == ThreadModel && a.decommit_policy == DecommitPolicy);
    lock_arena<ThreadModel>(a);
    maybe_decommit_free_extents<ThreadModel, DecommitPolicy>(a);
    unlock_arena<ThreadModel, DecommitPolicy>(a);
}

template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void release_unused_memory(arena& a)
{
    fm_debug3_assert(a.thread_model == ThreadModel && a.decommit_policy == DecommitPolicy);
    if (!atomic_load(&a.reservation_state, memory_order::acquire))
        return;
    reserve_arena_addr_range(a);
    if (a.give_back_empty_slabs)
        a.give_back_empty_slabs(a.resource);
    // The call above skips pools that other threads have locked.
    if (ThreadModel == thread_model::multi_threaded && a.give_back_empty_slabs_of_all_pools)
        a.give_back_empty_slabs_of_all_pools(a.resource, true);
    lock_arena<ThreadModel>(a);
    // decommit_extents_on_free_lists() misses free extents that automatic decommitting and allocations have taken
    // off the lists. Those may keep their commit charge.
    while (ThreadModel == thread_model::multi_threaded &&
           a.num_unlisted_free_extents > a.num_extents_being_decommitted_forcibly)
    {
        unlock_arena_without_decommitting<ThreadModel, DecommitPolicy>(a);
        std::this_thread::yield();
        lock_arena<ThreadModel>(a);
    }
    if constexpr (ThreadModel == thread_model::multi_threaded)
        free_pending_extents<DecommitPolicy>(a);
    decommit_extents_on_free_lists<ThreadModel, DecommitPolicy>(a, true);
#ifndef FM_NO_DEBUG3
    assert_decommit_worklist_matches_free_lists<DecommitPolicy>(a);
#endif
    unlock_arena<ThreadModel, DecommitPolicy>(a);
}

template<thread_model ThreadModel>
u32 allocate_extent(arena& a, u32 bytes, u32 alignment, u32 slab, u32 array_bytes)
{
    return dispatch_on_decommit_policy(a, [&]<decommit_policy DecommitPolicy>() {
        return allocate_extent<ThreadModel, DecommitPolicy>(a, bytes, alignment, slab, array_bytes);
    });
}

template<thread_model ThreadModel>
void deallocate_extent(arena& a, u32 first, u32 bytes, u32 slab, u32 array_bytes)
{
    dispatch_on_decommit_policy(a, [&]<decommit_policy DecommitPolicy>() {
        deallocate_extent<ThreadModel, DecommitPolicy>(a, first, bytes, slab, array_bytes);
    });
}

template<thread_model ThreadModel>
void decommit_free_extents_if_due(arena& a)
{
    dispatch_on_decommit_policy(a, [&]<decommit_policy DecommitPolicy>() {
        decommit_free_extents_if_due<ThreadModel, DecommitPolicy>(a);
    });
}

#define FM_INSTANTIATE_ARENA_FUNCTIONS(ThreadModel, DecommitPolicy)                                        \
    template u32 allocate_extent<ThreadModel, DecommitPolicy>(arena&, u32, u32, u32, u32);                 \
    template void deallocate_extent<ThreadModel, DecommitPolicy>(arena&, u32, u32, u32, u32);              \
    template void decommit_free_extents_if_due<ThreadModel, DecommitPolicy>(arena&);                       \
    template void release_unused_memory<ThreadModel, DecommitPolicy>(arena&);

FM_INSTANTIATE_ARENA_FUNCTIONS(thread_model::single_threaded, decommit_policy::none)
FM_INSTANTIATE_ARENA_FUNCTIONS(thread_model::single_threaded, decommit_policy::freed_byte_threshold)
FM_INSTANTIATE_ARENA_FUNCTIONS(thread_model::single_threaded, decommit_policy::committed_free_byte_watermarks)
FM_INSTANTIATE_ARENA_FUNCTIONS(thread_model::multi_threaded, decommit_policy::none)
FM_INSTANTIATE_ARENA_FUNCTIONS(thread_model::multi_threaded, decommit_policy::freed_byte_threshold)
FM_INSTANTIATE_ARENA_FUNCTIONS(thread_model::multi_threaded, decommit_policy::committed_free_byte_watermarks)

#undef FM_INSTANTIATE_ARENA_FUNCTIONS

template u32 allocate_extent<thread_model::single_threaded>(arena&, u32, u32, u32, u32);
template u32 allocate_extent<thread_model::multi_threaded>(arena&, u32, u32, u32, u32);
template void deallocate_extent<thread_model::single_threaded>(arena&, u32, u32, u32, u32);
template void deallocate_extent<thread_model::multi_threaded>(arena&, u32, u32, u32, u32);
template void decommit_free_extents_if_due<thread_model::single_threaded>(arena&);
template void decommit_free_extents_if_due<thread_model::multi_threaded>(arena&);

#ifdef _WIN32
void reenable_large_pages()
{
    atomic_store(&large_page_commit_failure, u64{0}, memory_order::relaxed);
}

bool is_large_page_commit_enabled()
{
    return !atomic_load(&large_page_commit_failure, memory_order::relaxed);
}

u32 large_page_commit_error()
{
    return (u32)atomic_load(&large_page_commit_failure, memory_order::relaxed);
}
#endif

} // namespace floormat::slab::detail
