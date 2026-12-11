#include "slab-arena.hpp"
#include "assert.hpp"
#include "atomic.hpp"
#include "start-lifetime-as.hpp"
#include "superpage.hpp"
#include "valgrind.hpp"
#include "stl/thread.hpp"
#include <bit>
#include <cstring>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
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
constexpr u64 min_free_bytes_for_decommit = 64 << 20;
constexpr u32 min_extent_bytes_for_decommit = 64 << 10;

usize round_up(usize x, usize multiple) { return (x + multiple - 1) / multiple * multiple; }

void begin_extent_allocation(arena& a)
{
    if (a.thread_model == thread_model::multi_threaded)
    {
        u32 expected = 0;
        while (!atomic_compare_exchange(&a.is_extent_allocation_in_progress, expected, 1u, memory_order::acquire))
        {
            while (atomic_load(&a.is_extent_allocation_in_progress, memory_order::relaxed))
                std::this_thread::yield();
            expected = 0;
        }
    }
}

void end_extent_allocation(arena& a)
{
    if (a.thread_model == thread_model::multi_threaded)
        atomic_store(&a.is_extent_allocation_in_progress, 0u, memory_order::release);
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
volatile u8 large_pages_enabled = 1;
volatile u32 large_page_commit_error_code = 0;
#endif

bool superpages_enabled()
{
#ifdef _WIN32
    return sizeof(void*) == 8 && atomic_load(&large_pages_enabled, memory_order::relaxed) &&
           windows_enable_large_pages().page == superpage_bytes && find_VirtualAlloc2();
#elifdef __linux__
    const superpage_mode mode = linux_superpage_mode();
    return sizeof(void*) == 8 && (mode == superpage_mode::always || mode == superpage_mode::madvise);
#else
    return false;
#endif
}

void commit_superpage(arena& a, u32 i)
{
    char* const p = a.base + a.bytes_until_superpages + (usize)i * superpage_bytes;
#ifdef _WIN32
    constexpr ULONG flags = MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER;
    SetLastError(ERROR_SUCCESS);
    const bool is_large_page_commit_tried = atomic_load(&large_pages_enabled, memory_order::relaxed);
    if (!is_large_page_commit_tried ||
        !find_VirtualAlloc2()(nullptr, p, superpage_bytes, flags | MEM_LARGE_PAGES, PAGE_READWRITE, nullptr, 0))
    {
        // A call that skipped the large page commit would undo a concurrent reenable_large_pages().
        if (is_large_page_commit_tried && atomic_exchange(&large_pages_enabled, u8{0}, memory_order::relaxed))
        {
            char buf[128], message[320];
            const auto err = (u32)GetLastError();
            atomic_store(&large_page_commit_error_code, err, memory_order::relaxed);
            snformat(message, "warning: slab::memory_resource: MEM_LARGE_PAGES commit failed, "
                              "using small pages from now on: {} (GetLastError 0x{:08x})",
                     get_win32_error_string(buf, err), err);
            WARN << message;
        }
        if (!find_VirtualAlloc2()(nullptr, p, superpage_bytes, flags, PAGE_READWRITE, nullptr, 0))
            abort_with_win32_error("commit", superpage_bytes);
    }
#else
    a.memory.commit((usize)(p - a.memory.data()), superpage_bytes);
#if defined __linux__ && defined MADV_HUGEPAGE
    if (linux_superpage_mode() == superpage_mode::madvise)
        (void)madvise(p, superpage_bytes, MADV_HUGEPAGE);
#endif
#endif
    a.committed_superpage_bitmap[i / 64] |= u64{1} << (i % 64);
}

void recommit_arena_bytes(arena& a, usize begin, usize end)
{
    const usize base_offset = (usize)(a.base - a.memory.data());
    if (a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages)
        a.memory.commit(base_offset + begin, end - begin);
    else
    {
        if (begin < a.bytes_until_superpages)
            a.memory.commit(base_offset + begin, a.bytes_until_superpages - begin);
#ifdef _WIN32
        const u32 first = begin < a.bytes_until_superpages ? 0
                          : (u32)((begin - a.bytes_until_superpages) / superpage_bytes);
        const u32 last = (u32)(round_up(end - a.bytes_until_superpages, superpage_bytes) / superpage_bytes);
        for (u32 i = first; i < last; i++)
            if (!(a.committed_superpage_bitmap[i / 64] & u64{1} << (i % 64)))
                commit_superpage(a, i);
#else
        const usize start = begin < a.bytes_until_superpages ? a.bytes_until_superpages : begin;
        a.memory.commit(base_offset + start, end - start);
#if defined __linux__ && defined MADV_HUGEPAGE
        if (linux_superpage_mode() == superpage_mode::madvise)
        {
            const usize page = virtual_memory::page_size();
            const usize advice_begin = start / page * page, advice_end = round_up(end, page);
            (void)madvise(a.base + advice_begin, advice_end - advice_begin, MADV_HUGEPAGE);
        }
#endif
#endif
    }
}

// Commits the bytes [begin, end) from a.base below a.bytes_until_superpages and the 2 MiB pages
// [first_superpage, num_superpages) past it. Earlier superpages may have been decommitted.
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
            commit_superpage(a, i);
        if (first_superpage < num_superpages)
            atomic_store(&a.num_committed_superpages, num_superpages, memory_order::release);
    }
}

constexpr u32 bytes_per_pagemap_entry = arena::bytes_per_pagemap_entry;
constexpr u32 extent_start_mask = (1u << arena::num_extent_start_bits) - 1;
constexpr u32 no_free_extent = (u32)-1;
constexpr u32 min_free_extent_size_log2 = std::countr_zero(bytes_per_pagemap_entry / 16);
constexpr u32 num_free_lists_per_first_level_index_log2 =
    std::countr_zero(arena::num_free_lists_per_first_level_index);

// A free extent's pages are those wholly between its first and last 16 bytes. Only they get decommitted.
struct free_extent_state
{
    bool has_decommitted_pages = false, has_committed_pages = true;
    // An extent freed since free extents were last decommitted stays committed until the next time.
    bool is_freed_since_decommitting = true;
    // From deallocate_extent(). The next decommitting includes the extent, even when small or recently freed.
    bool needs_decommitting = false;
};

// The first 16 bytes of a free extent, whose last 16 hold its start. Offsets and sizes are in 16-byte units.
struct free_extent_header
{
    u32 size, prev, next;
    free_extent_state state;
};
static_assert(sizeof(free_extent_header) == 16);

// In bytes from the arena's base.
struct extent_bounds
{
    usize start, end;
    free_extent_state state;
};

struct free_list_index
{
    u32 first_level_index, second_level_index;
};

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

u32 slab_index(u32 entry)
{
    return entry >> arena::num_extent_start_bits;
}

// Keeps the entry's low bits, which write_extent_pagemap_entries() may change meanwhile.
u32 exchange_slab_index(arena& a, u32 unit, u32 slab)
{
    u32 entry = load_pagemap_entry(a, unit), new_entry;
    do
        new_entry = slab << arena::num_extent_start_bits | (entry & extent_start_mask);
    while (!atomic_compare_exchange_weak(&a.pagemap[unit], entry, new_entry, memory_order::relaxed));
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

// Writes slab into the entries of units whose first byte lies in [start, end), and marks where the extent begins
// and ends. A lock-free deallocate() may read an entry at any time, so each store writes its final value.
void write_extent_pagemap_entries(arena& a, usize start, usize end, u32 slab)
{
    const u32 entry = slab << arena::num_extent_start_bits;
    for (u32 u = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
         u < end / bytes_per_pagemap_entry; u++)
        store_pagemap_entry(a, u, entry);
    if (end % bytes_per_pagemap_entry)
        store_pagemap_entry(a, (u32)(end / bytes_per_pagemap_entry),
                            entry | (u32)(end % bytes_per_pagemap_entry / 16));
    if (start % bytes_per_pagemap_entry)
    {
        // Keeps the slab index, which a lock-free push_pending_array_extent() may change meanwhile.
        const u32 u = (u32)(start / bytes_per_pagemap_entry);
        u32 entry = load_pagemap_entry(a, u), new_entry;
        do
            new_entry = (entry & ~extent_start_mask) | (u32)(start % bytes_per_pagemap_entry / 16);
        while (!atomic_compare_exchange_weak(&a.pagemap[u], entry, new_entry, memory_order::relaxed));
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

free_list_index free_list_of_size(usize size)
{
    constexpr u32 num_first_level_indexes = arena::num_first_level_indexes;
    constexpr u32 second_level_mask = arena::num_free_lists_per_first_level_index - 1;
    const u32 log2 = (u32)std::bit_width(size) - 1;
    fm_debug_assert(log2 >= min_free_extent_size_log2);
    if (log2 - min_free_extent_size_log2 >= num_first_level_indexes)
        return {num_first_level_indexes - 1, second_level_mask};
    else
        return {log2 - min_free_extent_size_log2,
                (u32)(size >> (log2 - num_free_lists_per_first_level_index_log2)) & second_level_mask};
}

free_extent_header load_free_extent_header(const arena& a, u32 start)
{
    return load_from_free_extent<free_extent_header>(a.base + (usize)start * 16);
}

void store_free_extent_header(arena& a, u32 start, const free_extent_header& h)
{
    store_into_free_extent(a.base + (usize)start * 16, h);
}

// The bounds are in 16-byte units.
void insert_into_free_list(arena& a, u32 start, u32 end, free_extent_state state = {})
{
    const auto [fl, sl] = free_list_of_size(end - start);
    const bool is_list_empty = !(a.free_extent_lists.second_level_bitmaps[fl] & 1u << sl);
    const u32 next = is_list_empty ? no_free_extent : a.free_extent_lists.first_extents[fl][sl];
    store_free_extent_header(a, start, {end - start, no_free_extent, next, state});
    store_into_free_extent(a.base + (usize)end * 16 - 16, start);
    if (next != no_free_extent)
    {
        free_extent_header h = load_free_extent_header(a, next);
        h.prev = start;
        store_free_extent_header(a, next, h);
    }
    a.free_extent_lists.first_extents[fl][sl] = start;
    a.free_extent_lists.second_level_bitmaps[fl] |= 1u << sl;
    a.free_extent_lists.first_level_bitmap |= 1u << fl;
    a.free_extent_bytes += (u64)(end - start) * 16;
}

void remove_from_free_list(arena& a, u32 start)
{
    const free_extent_header h = load_free_extent_header(a, start);
    a.free_extent_bytes -= (u64)h.size * 16;
    const auto [fl, sl] = free_list_of_size(h.size);
    if (h.prev != no_free_extent)
    {
        free_extent_header prev = load_free_extent_header(a, h.prev);
        prev.next = h.next;
        store_free_extent_header(a, h.prev, prev);
    }
    else
        a.free_extent_lists.first_extents[fl][sl] = h.next;
    if (h.next != no_free_extent)
    {
        free_extent_header next = load_free_extent_header(a, h.next);
        next.prev = h.prev;
        store_free_extent_header(a, h.next, next);
    }
    else if (h.prev == no_free_extent)
    {
        a.free_extent_lists.second_level_bitmaps[fl] &= ~(1u << sl);
        if (!a.free_extent_lists.second_level_bitmaps[fl])
            a.free_extent_lists.first_level_bitmap &= ~(1u << fl);
    }
}

// Returns a free extent of at least size 16-byte units, taken off its list, or {0, 0} when none is that large.
// As with TLSF's mapping_search(), an extent on the size's own list may be missed.
extent_bounds take_free_extent(arena& a, usize size)
{
    const u32 log2 = (u32)std::bit_width(size) - 1;
    const usize rounded = size + (usize{1} << (log2 - num_free_lists_per_first_level_index_log2)) - 1;
    fm_assert((u32)std::bit_width(rounded) - 1 - min_free_extent_size_log2
              < arena::num_first_level_indexes);
    auto [fl, sl] = free_list_of_size(rounded);
    u32 sl_bitmap = a.free_extent_lists.second_level_bitmaps[fl] & ~0u << sl;
    if (!sl_bitmap)
    {
        const u32 fl_bitmap = fl + 1 < arena::num_first_level_indexes
                              ? a.free_extent_lists.first_level_bitmap & ~0u << (fl + 1) : 0;
        if (!fl_bitmap)
            return {};
        fl = (u32)std::countr_zero(fl_bitmap);
        sl_bitmap = a.free_extent_lists.second_level_bitmaps[fl];
    }
    sl = (u32)std::countr_zero(sl_bitmap);
    const u32 start = a.free_extent_lists.first_extents[fl][sl];
    const auto h = load_free_extent_header(a, start);
    remove_from_free_list(a, start);
    return {(usize)start * 16, ((usize)start + h.size) * 16, h.state};
}

void subtract_from_net_bytes_freed(arena& a, u64 bytes)
{
    a.net_bytes_freed_since_decommitting -= bytes < a.net_bytes_freed_since_decommitting
                                            ? bytes : a.net_bytes_freed_since_decommitting;
}

// Puts the extent [start, end) on a free list, merged with the free extents on either side.
void put_extent_on_free_list(arena& a, usize start, usize end, bool needs_decommitting = false)
{
#if fm_ASAN
    __asan_poison_memory_region(a.base + start, end - start);
#endif
    constexpr u32 free_entry = arena::free_extent_marker << arena::num_extent_start_bits;
    usize merged_start = start, merged_end = end, largest_part_bytes = end - start;
    // The largest part decides is_freed_since_decommitting, so small frees can't keep a large extent committed.
    free_extent_state state{.needs_decommitting = needs_decommitting};
    if (start > 0 && slab_index(load_pagemap_entry(a, (u32)((start - 1) / bytes_per_pagemap_entry)))
                     == arena::free_extent_marker)
    {
        merged_start = (usize)load_from_free_extent<u32>(a.base + start - 16) * 16;
        const auto h = load_free_extent_header(a, (u32)(merged_start / 16));
        state.has_decommitted_pages = h.state.has_decommitted_pages;
        state.needs_decommitting |= h.state.needs_decommitting;
        if (start - merged_start > largest_part_bytes)
        {
            largest_part_bytes = start - merged_start;
            state.is_freed_since_decommitting = h.state.is_freed_since_decommitting;
        }
        remove_from_free_list(a, (u32)(merged_start / 16));
    }
    if (end < (usize)a.bump_offset * 16 &&
        slab_index(load_pagemap_entry(a, (u32)((end + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry)))
        == arena::free_extent_marker)
    {
        const auto h = load_free_extent_header(a, (u32)(end / 16));
        merged_end = end + (usize)h.size * 16;
        state.has_decommitted_pages |= h.state.has_decommitted_pages;
        state.needs_decommitting |= h.state.needs_decommitting;
        if (merged_end - end > largest_part_bytes)
            state.is_freed_since_decommitting = h.state.is_freed_since_decommitting;
        remove_from_free_list(a, (u32)(end / 16));
    }
    for (u32 u = (u32)((start + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
         u < end / bytes_per_pagemap_entry; u++)
        store_pagemap_entry(a, u, free_entry);
    if (end % bytes_per_pagemap_entry)
        store_pagemap_entry(a, (u32)(end / bytes_per_pagemap_entry),
                            free_entry | (merged_end == end ? (u32)(end % bytes_per_pagemap_entry / 16) : 0));
    if (start % bytes_per_pagemap_entry && merged_start < start)
        store_pagemap_entry(a, (u32)(start / bytes_per_pagemap_entry), free_entry);
    insert_into_free_list(a, (u32)(merged_start / 16), (u32)(merged_end / 16), state);
}

// Returns a free extent holding bytes at a multiple of alignment, taken off its list, or {0, 0} if none is found.
// Like take_free_extent(), it may miss an extent that fits.
extent_bounds take_fitting_free_extent(arena& a, u32 bytes, u32 alignment)
{
    const u32 padding = alignment > 16 ? alignment - 16 : 0;
    // take_free_extent() may skip the list holding extents of bytes' own size, such as a pool's given-back slab.
    const auto [fl, sl] = free_list_of_size(bytes / 16);
    if (!(a.free_extent_lists.second_level_bitmaps[fl] & 1u << sl))
        return take_free_extent(a, ((usize)bytes + padding) / 16);
    else
    {
        const u32 start = a.free_extent_lists.first_extents[fl][sl];
        const auto h = load_free_extent_header(a, start);
        const usize end = ((usize)start + h.size) * 16;
        if (((usize)start * 16 + alignment - 1) / alignment * alignment + bytes <= end)
        {
            remove_from_free_list(a, start);
            return {(usize)start * 16, end, h.state};
        }
        else
            return take_free_extent(a, ((usize)bytes + padding) / 16);
    }
}

[[fm_noinline]] extent_bounds take_fitting_free_extent_from_all_lists(arena& a, u32 bytes, u32 alignment)
{
    for (u32 fl = 0; fl < arena::num_first_level_indexes; fl++)
        for (u32 lists = a.free_extent_lists.second_level_bitmaps[fl]; lists; lists &= lists - 1)
        {
            const u32 sl = (u32)std::countr_zero(lists);
            for (u32 start = a.free_extent_lists.first_extents[fl][sl]; start != no_free_extent; )
            {
                const auto h = load_free_extent_header(a, start);
                const usize first = ((usize)start * 16 + alignment - 1) / alignment * alignment;
                const usize end = ((usize)start + h.size) * 16;
                if (first + bytes <= end)
                {
                    remove_from_free_list(a, start);
                    return {(usize)start * 16, end, h.state};
                }
                else
                    start = h.next;
            }
        }
    return {};
}

// The last extent ends at bump_offset. Returns {0, 0} when it is in use or there is none.
extent_bounds take_last_extent_if_free(arena& a)
{
    const usize bump = (usize)a.bump_offset * 16;
    if (!bump || slab_index(load_pagemap_entry(a, (u32)((bump - 1) / bytes_per_pagemap_entry)))
                 != arena::free_extent_marker)
        return {};
    else
    {
        const u32 start = load_from_free_extent<u32>(a.base + bump - 16);
        const free_extent_state state = load_free_extent_header(a, start).state;
        remove_from_free_list(a, start);
        return {(usize)start * 16, bump, state};
    }
}

// The first bytes of an uncoalesced array extent. Offsets are in 16-byte units from the arena's base.
struct uncoalesced_array_extent_header
{
    u32 next, start, end;
};

// The bytes are those allocate_extent() got for the array extent at first.
void push_uncoalesced_array_extent(arena& a, u32 first, u32 bytes)
{
    const usize first_byte = (usize)first * 16;
    const extent_bounds e = find_extent(a, first_byte, bytes);
#if fm_ASAN
    __asan_poison_memory_region(a.base + e.start, e.end - e.start);
#endif
    const auto [fl, sl] = free_list_of_size(bytes / 16);
    u32& head = a.first_uncoalesced_array_extents[fl][sl];
    store_into_free_extent(a.base + first_byte,
                           uncoalesced_array_extent_header{head, (u32)(e.start / 16), (u32)(e.end / 16)});
    head = first;
    a.num_uncoalesced_array_extents++;
    a.uncoalesced_array_extent_bytes += e.end - e.start;
}

// Each test reads the header of another freed array, likely a cache miss.
constexpr u32 max_uncoalesced_array_extents_tested = 8;

// Returns the offset in 16-byte units of bytes at a multiple of alignment, in an uncoalesced array extent on
// the list for bytes, taken off it, or (u32)-1 when none of its first max_uncoalesced_array_extents_tested fits.
u32 take_uncoalesced_array_extent(arena& a, u32 bytes, u32 alignment, [[maybe_unused]] u32 array_bytes)
{
    const auto [fl, sl] = free_list_of_size(bytes / 16);
    u32 previous = (u32)-1, current = a.first_uncoalesced_array_extents[fl][sl];
    for (u32 i = 0; i < max_uncoalesced_array_extents_tested && current != (u32)-1; i++)
    {
        const usize freed_first_byte = (usize)current * 16;
        const auto h = load_from_free_extent<uncoalesced_array_extent_header>(a.base + freed_first_byte);
        const usize start = (usize)h.start * 16, end = (usize)h.end * 16;
        const usize first = (start + alignment - 1) / alignment * alignment, last = first + bytes;
        // find_extent() must find the same bounds from the new first and bytes.
        if (first - start >= bytes_per_pagemap_entry || last > end || end - last >= bytes_per_pagemap_entry)
        {
            previous = current;
            current = h.next;
        }
        else
        {
            if (previous == (u32)-1)
                a.first_uncoalesced_array_extents[fl][sl] = h.next;
            else
            {
                char* const p = a.base + (usize)previous * 16;
                auto previous_header = load_from_free_extent<uncoalesced_array_extent_header>(p);
                previous_header.next = h.next;
                store_into_free_extent(p, previous_header);
            }
            a.num_uncoalesced_array_extents--;
            a.uncoalesced_array_extent_bytes -= end - start;
            subtract_from_net_bytes_freed(a, end - start);
            const u32 unit = (u32)((freed_first_byte + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
            const u32 old_slab = exchange_slab_index(a, unit, arena::array_extent_marker);
            fm_assert(old_slab == arena::freed_array_extent_marker);
#ifndef FM_NO_DEBUG3
            (void)exchange_slab_index(a, unit + 1, arena::array_extent_marker);
            store_array_extent_size(a, (u32)(first / 16), array_bytes);
#endif
            return (u32)(first / 16);
        }
    }
    return (u32)-1;
}

void coalesce_array_extents(arena& a)
{
    for (u32 fl = 0; fl < arena::num_first_level_indexes; fl++)
        for (u32 sl = 0; sl < arena::num_free_lists_per_first_level_index; sl++)
        {
            u32 first = a.first_uncoalesced_array_extents[fl][sl];
            a.first_uncoalesced_array_extents[fl][sl] = (u32)-1;
            while (first != (u32)-1)
            {
                const auto h = load_from_free_extent<uncoalesced_array_extent_header>(a.base + (usize)first * 16);
                put_extent_on_free_list(a, (usize)h.start * 16, (usize)h.end * 16);
                first = h.next;
            }
        }
    a.num_uncoalesced_array_extents = 0;
    a.uncoalesced_array_extent_bytes = 0;
}

struct pending_extent_header
{
    u32 next, bytes, slab;
    bool needs_decommitting;
};

void push_pending_extent(arena& a, u32 first, u32 bytes, u32 slab, bool needs_decommitting = false)
{
    char* const p = a.base + (usize)first * 16;
#if fm_ASAN
    __asan_poison_memory_region(p, bytes);
#endif
    pending_extent_header h{atomic_load(&a.first_pending_extent, memory_order::relaxed), bytes, slab,
                            needs_decommitting};
    do
        store_into_free_extent(p, h);
    while (!atomic_compare_exchange_weak(&a.first_pending_extent, h.next, first, memory_order::release));
}

void free_pending_extents(arena& a)
{
    if (atomic_load(&a.first_pending_extent, memory_order::relaxed) != (u32)-1)
    {
        u32 first = atomic_exchange(&a.first_pending_extent, (u32)-1, memory_order::acquire);
        while (first != (u32)-1)
        {
            const usize first_byte = (usize)first * 16;
            const auto h = load_from_free_extent<pending_extent_header>(a.base + first_byte);
            const u32 unit = (u32)((first_byte + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
            if (h.slab == arena::array_extent_marker)
            {
                fm_assert(slab_index(load_pagemap_entry(a, unit)) == arena::freed_array_extent_marker);
                push_uncoalesced_array_extent(a, first, h.bytes);
            }
            else
            {
                fm_assert(slab_index(load_pagemap_entry(a, unit)) == h.slab);
                const auto e = find_extent(a, first_byte, h.bytes);
                put_extent_on_free_list(a, e.start, e.end, h.needs_decommitting);
            }
            a.net_bytes_freed_since_decommitting += h.bytes;
            first = h.next;
        }
    }
}

void decommit_free_extent_pages(arena& a, usize begin, usize end)
{
    const usize base_offset = (usize)(a.base - a.memory.data());
#ifdef _WIN32
    if (a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages)
        a.memory.decommit(base_offset + begin, end - begin);
    else
    {
        if (begin < a.bytes_until_superpages)
            a.memory.decommit(base_offset + begin, a.bytes_until_superpages - begin);
        const usize start = begin < a.bytes_until_superpages ? a.bytes_until_superpages : begin;
        const u32 first = (u32)(round_up(start - a.bytes_until_superpages, superpage_bytes)
                                 / superpage_bytes);
        const u32 last = (u32)((end - a.bytes_until_superpages) / superpage_bytes);
        for (u32 i = first; i < last; i++)
            if (a.committed_superpage_bitmap[i / 64] & u64{1} << (i % 64))
            {
                char* const p = a.base + a.bytes_until_superpages + (usize)i * superpage_bytes;
                if (!VirtualFree(p, superpage_bytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
                    abort_with_win32_error("decommit superpage", superpage_bytes);
                a.committed_superpage_bitmap[i / 64] &= ~(u64{1} << (i % 64));
            }
    }
#else
    a.memory.decommit(base_offset + begin, end - begin);
#if defined __linux__ && defined MADV_NOHUGEPAGE
    const usize end_below_superpages =
        a.bytes_until_superpages == no_superpages || end <= a.bytes_until_superpages ? end : a.bytes_until_superpages;
    if (begin < end_below_superpages && virtual_memory::is_mapping_replaced_by_decommit())
        (void)madvise(a.base + begin, end_below_superpages - begin, MADV_NOHUGEPAGE);
#endif
#if fm_ASAN
    __asan_poison_memory_region(a.base + begin, end - begin);
#endif
#endif
}

// is_forced also decommits recently freed extents and those under min_extent_bytes_for_decommit.
void decommit_extents_on_free_lists(arena& a, bool is_forced)
{
    coalesce_array_extents(a);
    const usize page = virtual_memory::page_size();
    for (u32 fl = 0; fl < arena::num_first_level_indexes; fl++)
        for (u32 sl = 0; sl < arena::num_free_lists_per_first_level_index; sl++)
        {
            if (!(a.free_extent_lists.second_level_bitmaps[fl] & 1u << sl))
                continue;
            u32 first = a.free_extent_lists.first_extents[fl][sl];
            while (first != no_free_extent)
            {
                auto h = load_free_extent_header(a, first);
                if (h.state.is_freed_since_decommitting && !is_forced && !h.state.needs_decommitting)
                {
                    h.state.is_freed_since_decommitting = false;
                    store_free_extent_header(a, first, h);
                }
                else if (h.state.has_committed_pages &&
                         (is_forced || h.state.needs_decommitting ||
                          (u64)h.size * 16 >= min_extent_bytes_for_decommit))
                {
                    const usize start = (usize)first * 16, end = start + (usize)h.size * 16;
                    const usize begin = round_up(start + 16, page);
                    const usize last = (end - 16) / page * page;
                    if (begin < last)
                    {
                        decommit_free_extent_pages(a, begin, last);
                        h.state.has_decommitted_pages = true;
                        a.num_extents_decommitted++;
                    }
                    h.state.has_committed_pages = false;
                    h.state.is_freed_since_decommitting = false;
                    h.state.needs_decommitting = false;
                    store_free_extent_header(a, first, h);
                }
                first = h.next;
            }
        }
    a.net_bytes_freed_since_decommitting = 0;
}

void maybe_decommit_free_extents(arena& a)
{
    if (a.net_bytes_freed_since_decommitting >= min_free_bytes_for_decommit &&
        a.free_extent_bytes + a.uncoalesced_array_extent_bytes >= min_free_bytes_for_decommit)
        decommit_extents_on_free_lists(a, false);
}

} // namespace

arena::~arena() noexcept
{
#if fm_ASAN
    // ASan on Windows doesn't intercept VirtualFree, so the slabs would stay poisoned after the release.
    if (base)
        __asan_unpoison_memory_region(base, (usize)bump_offset * 16);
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
        a.max_bump_offset = max_offset < (u32)-1 ? (u32)max_offset : (u32)-1;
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
        a.pagemap_memory.reserve(pagemap_bytes + bitmap_bytes);
        a.pagemap = reinterpret_cast<u32*>(a.pagemap_memory.data());
        if (bitmap_bytes)
        {
            a.pagemap_memory.commit(pagemap_bytes, bitmap_bytes);
            a.committed_superpage_bitmap = start_lifetime_as_array<u64>(a.pagemap_memory.data() + pagemap_bytes,
                                                                         bitmap_bytes / sizeof(u64));
        }
        for (auto& lists : a.first_uncoalesced_array_extents)
            for (u32& first : lists)
                first = (u32)-1;
        atomic_store(&a.reservation_state, 2u, memory_order::release);
    }
}

u32 allocate_extent(arena& a, u32 bytes, u32 alignment, u32 slab, u32 array_bytes)
{
    const bool is_single_threaded = a.thread_model == thread_model::single_threaded;
    reserve_arena_addr_range(a);
    begin_extent_allocation(a);
    if (!is_single_threaded)
        free_pending_extents(a);
    maybe_decommit_free_extents(a);
    u32 uncoalesced_array_extent_offset = (u32)-1;
    if (slab == arena::array_extent_marker)
    {
        if (is_single_threaded)
            a.num_allocated_array_extents++;
        else
            atomic_fetch_add(&a.num_allocated_array_extents, 1u, memory_order::relaxed);
        uncoalesced_array_extent_offset = take_uncoalesced_array_extent(a, bytes, alignment, array_bytes);
    }
    if (uncoalesced_array_extent_offset != (u32)-1)
    {
        end_extent_allocation(a);
        return uncoalesced_array_extent_offset;
    }
    else
    {
        extent_bounds f = take_fitting_free_extent(a, bytes, alignment);
        if (!f.end && a.num_uncoalesced_array_extents)
        {
            coalesce_array_extents(a);
            f = take_fitting_free_extent(a, bytes, alignment);
        }
        if (!f.end && atomic_load(&a.first_pool_needing_empty_slab_check, memory_order::relaxed) != (u32)-1)
        {
            const auto give_back_empty_slabs = a.give_back_empty_slabs;
            void* const resource = a.resource;
            end_extent_allocation(a);
            give_back_empty_slabs(resource);
            begin_extent_allocation(a);
            // Other threads may have freed arrays during the call.
            if (!is_single_threaded)
                free_pending_extents(a);
            f = take_fitting_free_extent(a, bytes, alignment);
            if (!f.end && a.num_uncoalesced_array_extents)
            {
                coalesce_array_extents(a);
                f = take_fitting_free_extent(a, bytes, alignment);
            }
        }
        // The bump path below starts at a free extent ending at bump_offset. That extent may hold the bytes, since
        // take_fitting_free_extent() can skip one that does.
        if (!f.end)
            f = take_last_extent_if_free(a);
allocate_from_free_extent:
        if (f.end && round_up(f.start, alignment) + bytes <= f.end)
        {
            const usize first = round_up(f.start, alignment), last = first + bytes;
            const usize start = first - f.start >= bytes_per_pagemap_entry ? first : f.start;
            const usize end = f.end - last >= bytes_per_pagemap_entry ? last : f.end;
            if (f.state.has_decommitted_pages)
            {
                recommit_arena_bytes(a, start, end);
                if (start > f.start)
                    recommit_arena_bytes(a, start - 16, start);
                if (end < f.end)
                    recommit_arena_bytes(a, end, end + 16);
            }
            else
                subtract_from_net_bytes_freed(a, end - start);
            write_extent_pagemap_entries(a, start, end, slab);
            if (start > f.start)
                insert_into_free_list(a, (u32)(f.start / 16), (u32)(start / 16), f.state);
            if (end < f.end)
                insert_into_free_list(a, (u32)(end / 16), (u32)(f.end / 16), f.state);
#ifndef FM_NO_DEBUG3
            if (slab == arena::array_extent_marker)
                store_array_extent_size(a, (u32)(first / 16), array_bytes);
#endif
            end_extent_allocation(a);
            return (u32)(first / 16);
        }
        else
        {
            const usize bump = (usize)a.bump_offset * 16;
            const usize start = f.end ? f.start : bump;
            const usize first = (start + alignment - 1) / alignment * alignment;
            const usize end = first + bytes;
            if (end > (usize)a.max_bump_offset * 16) [[unlikely]]
            {
                if (f.end)
                    insert_into_free_list(a, (u32)(f.start / 16), (u32)(f.end / 16), f.state);
                // The bounded lookup can miss fitting extents,
                // so search all lists before the arena runs out of space.
                f = take_fitting_free_extent_from_all_lists(a, bytes, alignment);
                if (f.end)
                    goto allocate_from_free_extent;
                fm_abort("slab::memory_resource: %zu-byte reservation used up", a.arena_reservation_bytes);
            }
            if (f.state.has_decommitted_pages)
                recommit_arena_bytes(a, f.start, bump);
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

            // The bytes below bump and their pagemap entries are committed, though start may lie below it.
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
            if (f.end && !f.state.has_decommitted_pages)
                subtract_from_net_bytes_freed(a, f.end - (has_free_front ? first : start));
            if (has_free_front)
                write_extent_pagemap_entries(a, start, first, arena::extent_commit_marker);
            write_extent_pagemap_entries(a, has_free_front ? first : start, end, slab);
#if fm_ASAN
            if (!has_free_front)
                __asan_poison_memory_region(a.base + start, first - start);
#endif
            atomic_store(&a.bump_offset, (u32)(end / 16), memory_order::relaxed);
            commit_arena_bytes(a, bump, end, first_superpage, num_superpages);
            if (has_free_front)
                put_extent_on_free_list(a, start, first);
#ifndef FM_NO_DEBUG3
            if (slab == arena::array_extent_marker)
                store_array_extent_size(a, (u32)(first / 16), array_bytes);
#endif
            end_extent_allocation(a);
            return (u32)(first / 16);
        }
    }
}

void deallocate_extent(arena& a, u32 first, u32 bytes, u32 slab, [[maybe_unused]] u32 array_bytes,
                       bool needs_decommitting)
{
    const u32 bump_offset = atomic_load(&a.bump_offset, memory_order::relaxed);
    fm_assert(first <= bump_offset && bytes <= (usize)(bump_offset - first) * 16);
    const usize first_byte = (usize)first * 16;
    const u32 unit = (u32)((first_byte + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
#ifdef FM_NO_DEBUG3
    fm_assert(slab_index(load_pagemap_entry(a, unit)) == slab);
#else
    const u32 first_slab = slab_index(load_pagemap_entry(a, unit));
    fm_assert(first_slab == slab || slab == arena::array_extent_marker &&
                                  first_slab == arena::array_extent_size_high_bit_marker);
#endif
    if (a.thread_model != thread_model::single_threaded)
    {
        fm_assert(slab != arena::array_extent_marker);
        push_pending_extent(a, first, bytes, slab, needs_decommitting);
    }
    else
    {
        if (slab == arena::array_extent_marker)
        {
            fm_assert(a.thread_model == thread_model::single_threaded);
            fm_debug3_assert(array_extent_bytes(a, unit, first_slab) == array_bytes);
            (void)exchange_slab_index(a, unit, arena::freed_array_extent_marker);
            a.num_allocated_array_extents--;
            push_uncoalesced_array_extent(a, first, bytes);
        }
        else
        {
            const extent_bounds e = find_extent(a, first_byte, bytes);
            put_extent_on_free_list(a, e.start, e.end, needs_decommitting);
        }
        a.net_bytes_freed_since_decommitting += bytes;
        maybe_decommit_free_extents(a);
    }
}

void push_pending_array_extent(arena& a, u32 first, u32 bytes, [[maybe_unused]] u32 array_bytes)
{
    fm_assert(a.thread_model != thread_model::single_threaded);
    const u32 bump_offset = atomic_load(&a.bump_offset, memory_order::relaxed);
    fm_assert(first <= bump_offset && bytes <= (usize)(bump_offset - first) * 16);
    const u32 unit = (u32)(((usize)first * 16 + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
#ifndef FM_NO_DEBUG3
    const u32 first_slab = slab_index(load_pagemap_entry(a, unit));
    fm_assert(first_slab == arena::array_extent_marker || first_slab == arena::array_extent_size_high_bit_marker);
    fm_debug3_assert(array_extent_bytes(a, unit, first_slab) == array_bytes);
#endif
    const u32 old_slab = exchange_slab_index(a, unit, arena::freed_array_extent_marker);
#ifdef FM_NO_DEBUG3
    fm_assert(old_slab == arena::array_extent_marker);
#else
    fm_assert(old_slab == first_slab);
#endif
    atomic_fetch_sub(&a.num_allocated_array_extents, 1u, memory_order::relaxed);
    push_pending_extent(a, first, bytes, arena::array_extent_marker);
}

void release_unused_memory(arena& a)
{
    if (!atomic_load(&a.reservation_state, memory_order::acquire))
        return;
    reserve_arena_addr_range(a);
    if (a.give_back_empty_slabs)
        a.give_back_empty_slabs(a.resource);
    begin_extent_allocation(a);
    if (a.thread_model != thread_model::single_threaded)
        free_pending_extents(a);
    decommit_extents_on_free_lists(a, true);
    end_extent_allocation(a);
}

void decommit_free_extents(arena& a)
{
    begin_extent_allocation(a);
    if (a.thread_model != thread_model::single_threaded)
        free_pending_extents(a);
    decommit_extents_on_free_lists(a, false);
    end_extent_allocation(a);
}

#ifdef _WIN32
void reenable_large_pages()
{
    atomic_store(&large_page_commit_error_code, u32{0}, memory_order::relaxed);
    atomic_store(&large_pages_enabled, u8{1}, memory_order::relaxed);
}

bool is_large_page_commit_enabled()
{
    return atomic_load(&large_pages_enabled, memory_order::relaxed);
}

u32 large_page_commit_error()
{
    return atomic_load(&large_page_commit_error_code, memory_order::relaxed);
}
#endif

} // namespace floormat::slab::detail
