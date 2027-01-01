#pragma once
#include "assert.hpp"
#include "defs.hpp"
#include "integer-types.hpp"
#include "virtual-memory.hpp"
#include <new>
#include <version>

namespace floormat::slab {

enum class thread_model : u8
{
    single_threaded,
    multi_threaded,
};

enum class buffer_source : u8
{
    slabs,
    guard_pages,
    operator_new,
};

enum class decommit_policy : u8
{
    // Leaves decommitting free extents to release_unused_memory().
    none,
    freed_byte_threshold,
    committed_free_byte_watermarks,
};

// A fraction from 0 to 1. The constructor takes only a constant expression, and a value outside that range
// doesn't compile.
struct fixed_point_fraction
{
    static constexpr u32 denominator = 1 << 24;
    u32 numerator;

    consteval fixed_point_fraction(double value);
};

consteval fixed_point_fraction::fixed_point_fraction(double value):
    numerator{(u32)(value * denominator + .5)}
{
    fm_assert(value >= 0 && value <= 1);
}

// When memory is short, these changes make a memory_resource hold less of it, at the cost of speed.
//
// 1. Call release_unused_memory() after freeing a lot. It gives back all it can, whatever the tunables are.
//    Without it, each pool by default keeps one empty slab until a new slab or large array finds no free extent.
//    Under multi_threaded, each thread has to call it, because it empties only the calling thread's caches.
// 2. Set bytes_until_superpages to no_superpages. Otherwise one live extent keeps its whole 2 MiB page committed.
// 3. Set all of these to 0. The arena then gives back free extents each time it allocates or frees one.
//    - emptied_slab_byte_reclaim_threshold
//    - freed_byte_decommit_threshold
//    - min_committed_free_byte_high_watermark
//    - committed_free_byte_high_watermark_fraction
//    - committed_free_byte_low_watermark_fraction
//    - decommit_delay_in_passes
//    - uncoalesced_byte_coalesce_threshold
//    - min_decommitted_extent_bytes
// 4. Set max_slab_bytes and max_first_slab_bytes to 8 KiB, the smallest allowed. Each buffer size in use takes at
//    least one slab, and a slab stays committed until all its buffers are free.
// 5. Under single_threaded, set is_slab_of_last_deallocation_cached to false. That also turns off the caches of
//    freed arrays. A cached array keeps its slab from being given back.
// 6. Under multi_threaded, set max_kept_empty_owned_slab_bytes to 0. The constant max_thread_cache_bytes in
//    slab-allocator.hpp limits how many bytes of freed buffers each thread caches per pool.
//
// is_free_extent_decommitted_lazily can stay true. The system takes those pages back when it needs memory.
struct tunables
{
    static constexpr u32 no_superpages = (u32)-1;

    // A power of two, at most 64 GiB.
    usize arena_reservation_bytes = sizeof(void*) == 8 ? usize{64} << 30 : usize{256} << 20;
    // The first slab holds at most these bytes, unless one buffer needs more.
    u32 max_first_slab_bytes = 64 << 10;
    // From max_slab_bytes to 32 MiB. An array whose rounded size is larger gets a mapping of its own.
    u32 max_array_extent_bytes = sizeof(void*) == 8 ? 32 << 20 : 2 << 20;
    // A multiple of 64 KiB, or no_superpages. The arena's base lies this many bytes below a 2 MiB boundary.
    // Past it, one live extent keeps its whole 2 MiB page committed.
    u32 bytes_until_superpages = 1 << 20;
    slab::thread_model thread_model = slab::thread_model::single_threaded;
    // From 8 KiB to 2 MiB. An object whose rounded size is larger is allocated as an array.
    u32 max_slab_bytes = 256 << 10;
    // Under multi_threaded, takes the place of a larger max_slab_bytes for buffers over 8 KiB. Threads don't cache
    // those, and with 256 KiB slabs, replacing 16 KiB buffers took up to 20% longer.
    u32 max_slab_bytes_of_uncached_buffers = 64 << 10;
    bool is_slab_of_last_deallocation_cached = true;
    slab::buffer_source buffer_source = fm_LSAN || fm_VALGRIND || fm_ALLOC_TRACE_SHIM
                                        ? slab::buffer_source::operator_new
                                        : slab::buffer_source::slabs;
    bool has_pool_per_type = true;
    // Under multi_threaded, a thread keeps the slabs it emptied while they hold at most this many bytes per
    // pool, so allocating from them again takes no pool lock.
    u32 max_kept_empty_owned_slab_bytes = 1 << 20;
    // When true, a pool keeps one empty slab and gives back the others as each empties.
    bool is_empty_slab_given_back = true;
    // An arena with no fitting free extent uses more of its reservation while its pools' emptied slabs hold
    // at most this many bytes. Past it, the pools give those slabs back first.
    usize emptied_slab_byte_reclaim_threshold = 2 << 20;
    slab::decommit_policy decommit_policy = slab::decommit_policy::committed_free_byte_watermarks;
    // Under freed_byte_threshold, the arena decommits free extents once it has freed this many bytes since it last
    // did, less those reused. Under committed_free_byte_watermarks, a pass also needs that many freed.
    usize freed_byte_decommit_threshold = 64 << 20;
    // Under committed_free_byte_watermarks, a pass starts once free extents it may decommit hold more bytes than
    // this fraction of allocated extents' bytes, and more than min_committed_free_byte_high_watermark.
    fixed_point_fraction committed_free_byte_high_watermark_fraction = 1;
    usize min_committed_free_byte_high_watermark = 8 << 20;
    // The pass decommits extents put on a free list longest ago first, until those left hold at most this
    // fraction of allocated extents' bytes and at most the high watermark.
    fixed_point_fraction committed_free_byte_low_watermark_fraction = .5;
    // Automatic passes that skip a newly freed extent before one may decommit it. At most 31. Higher on Windows,
    // where decommitting isn't lazy, so reusing a decommitted extent costs a commit call.
#ifdef _WIN32
    u8 decommit_delay_in_passes = 16;
#else
    u8 decommit_delay_in_passes = 0;
#endif
    // Once freed arrays not yet merged hold this many bytes, allocation merges them with free extents beside them.
    // Merging them only in decommit passes and on allocations finding no free extent let the arena keep growing.
    usize uncoalesced_byte_coalesce_threshold = 64 << 20;
    // Free extents smaller than this stay committed until release_unused_memory().
    // By default, every slab holds at least 32 KiB.
    u32 min_decommitted_extent_bytes = 32 << 10;
    // When true, free extents reaching past bytes_until_superpages stay committed until release_unused_memory().
    // When false, they're decommitted with the others, and on Windows recommitted as small pages.
    bool is_free_superpage_kept_committed = false;
    // When true, the system takes automatically decommitted pages back only when it needs memory. Off on Windows,
    // where they count against RAM plus pagefile until release_unused_memory().
#ifdef _WIN32
    bool is_free_extent_decommitted_lazily = false;
#else
    bool is_free_extent_decommitted_lazily = true;
#endif
};

} // namespace floormat::slab

namespace floormat::slab::detail {

#ifdef __cpp_lib_hardware_interference_size
#if defined __GNUC__ && !defined __clang__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winterference-size"
#endif
constexpr inline usize hardware_destructive_interference_size = std::hardware_destructive_interference_size;
constexpr inline usize hardware_constructive_interference_size = std::hardware_constructive_interference_size;
#if defined __GNUC__ && !defined __clang__
#pragma GCC diagnostic pop
#endif
#else
constexpr inline usize hardware_destructive_interference_size = 64;
constexpr inline usize hardware_constructive_interference_size = 64;
#endif

// The address range a memory_resource takes the slabs of all its pools from. An extent is a contiguous run
// of its bytes, free or holding one array or one slab, with fewer than 4096 unused bytes before and after it.
struct arena
{
    static constexpr u32 bytes_per_pagemap_entry = 4096;
    // A pagemap entry holds a slab index above its low bits, and in them where in its unit the next extent
    // begins, in 16-byte units, or 0 when no extent begins inside the unit.
    static constexpr u32 num_extent_start_bits = 8;
    // A marker is a value pagemap entries hold in place of a slab index. The first two and last two units
    // starting inside a free extent, an array, or free bytes beside an extent being committed hold one.
    static constexpr u32 free_extent_marker = (1u << (32 - num_extent_start_bits)) - 1;
    static constexpr u32 array_extent_marker = free_extent_marker - 1;
    static constexpr u32 extent_commit_marker = free_extent_marker - 2;
    // The first and last unit starting inside a free extent whose pages a thread is decommitting.
    static constexpr u32 extent_decommit_marker = free_extent_marker - 3;
    // The slab index of the first and last unit starting inside an array on uncoalesced_array_extent_lists[i].
    static constexpr u32 freed_array_extent_markers[2] = {free_extent_marker - 4, free_extent_marker - 6};
    // The slab index of the first unit starting inside an array on the list of first_pending_extent.
    static constexpr u32 pending_array_extent_marker = free_extent_marker - 5;
    static constexpr u32 array_extent_size_high_bit_marker = free_extent_marker - 7;
    // As in TLSF, first-level index i covers free extents of [4 << i, 8 << i) KiB, a range its lists split evenly.
    // Extents of 64 MiB or more go on the last list, since no request exceeds 32 MiB plus alignment padding.
    static constexpr u32 num_first_level_indexes = 14, num_free_lists_per_first_level_index = 32;
    static constexpr u32 num_free_lists = num_first_level_indexes * num_free_lists_per_first_level_index;
    // A free extent's header counts passes in 5 bits.
    static constexpr u32 max_decommit_delay_in_passes = 31;

    virtual_memory memory, pagemap_memory;
    // reservation_state is 0 before reservation, 1 during it and 2 once the pointers are published.
    u32 reservation_state = 0;
    char* base = nullptr;
    // Debug3 stores an array's byte count minus one in the first two pagemap units starting inside its payload.
    // The first unit's marker holds bit 24, and the second holds the low 24 bits. Both keep their boundary bits.
    u32* pagemap = nullptr;
    // In 16-byte units from base. deallocate_extent() reads it without the arena's lock.
    u32 bump_offset = 0, max_bump_offset = 0;
    // reserve_arena_addr_range() sets it to no_superpages when the system isn't expected to back 2 MiB pages.
    u32 bytes_until_superpages;
    // 2 MiB pages past bytes_until_superpages whose initial commit began or finished, respectively.
    u32 num_superpage_commits_started = 0, num_committed_superpages = 0;
    u64* committed_superpage_bitmap = nullptr;
#ifdef _WIN32
    // Bit i is set while superpage i is committed with MEM_LARGE_PAGES.
    u64* large_page_superpage_bitmap = nullptr;
#endif
    usize arena_reservation_bytes, freed_byte_decommit_threshold, emptied_slab_byte_reclaim_threshold;
    usize uncoalesced_byte_coalesce_threshold, min_committed_free_byte_high_watermark;
    u32 min_decommitted_extent_bytes;
    fixed_point_fraction committed_free_byte_high_watermark_fraction, committed_free_byte_low_watermark_fraction;
    slab::thread_model thread_model;
    slab::decommit_policy decommit_policy;
    u8 decommit_delay_in_passes;
    bool is_free_superpage_kept_committed, is_free_extent_decommitted_lazily;
    u32 num_allocated_array_extents = 0;
    u64 free_extent_bytes = 0, uncoalesced_array_extent_bytes = 0;
    // Committed bytes of listed free extents and the designated victim an automatic pass may decommit, 0 under
    // decommit_policy::none. Splits of partly committed extents can make it count more.
    u64 decommittable_free_extent_bytes = 0;
    // Bytes of the extents freed since free extents were last decommitted, minus the bytes allocations took back
    // from those extents without decommitted pages, at least 0. Reusing older extents doesn't delay decommitting.
    u64 net_bytes_freed_since_decommitting = 0;
    // Times a free extent's pages got decommitted.
    u64 num_extents_decommitted = 0;
    // Decommitted 2 MiB pages that commit_superpage() committed again.
    u64 num_superpage_recommits = 0;
    // decommit_extents_on_free_lists() calls without is_forced.
    u64 num_automatic_decommit_passes = 0;
    // Free extents on no list while a thread commits or decommits pages without the lock.
    u32 num_unlisted_free_extents = 0;
    // Those that release_unused_memory() calls are decommitting.
    u32 num_extents_being_decommitted_forcibly = 0;
    // The decommit worklist holds the free extents that automatic passes visit. Its head was put on it last.
    // Both are extent ends in 16-byte units, or (u32)-1.
    u32 decommit_worklist_head = (u32)-1, decommit_worklist_tail = (u32)-1;
    // As in dlmalloc, a split's remainder stays off the free lists for the next allocations while no other does.
    // Bounds are in 16-byte units, and end is 0 when there is none. Having no header, it keeps its state here.
    u32 designated_victim_start = 0, designated_victim_end = 0, designated_victim_state = 0;
    struct {
        // Bit i is set when a list of first-level index i holds an extent.
        u32 first_level_bitmap = 0;
        // Bit j of element i is set when list i * num_free_lists_per_first_level_index + j holds an extent.
        u32 second_level_bitmaps[num_first_level_indexes] = {};
        // In 16-byte units from base. Valid while the list's bit is set.
        u32 first_extents[num_free_lists] = {};
    } free_extent_lists;
    // Lists of freed array extents, indexed by the parity of num_automatic_decommit_passes when each was freed.
    // allocate_extent() coalesces the extents before growing the arena.
    struct {
        // Bit i is set when a list of first-level index i holds an extent.
        u32 first_level_bitmap = 0;
        // Bit j of element i is set when list i * num_free_lists_per_first_level_index + j holds an extent.
        u32 second_level_bitmaps[num_first_level_indexes] = {};
        // In 16-byte units from base. Valid while the list's bit is set.
        u32 first_extents[num_free_lists] = {};
    } uncoalesced_array_extent_lists[2];
    u32 num_uncoalesced_array_extents = 0;
    // Gives back the empty slabs of the pools of resource, the memory_resource that owns the arena.
    void (*give_back_empty_slabs)(void* resource) noexcept = nullptr;
    // Gives back every pool's empty slabs, skipping pools whose lock is held unless should_wait_for_held_locks.
    void (*give_back_empty_slabs_of_all_pools)(void* resource, bool should_wait_for_held_locks) noexcept = nullptr;
    void* resource = nullptr;
#ifndef FM_NO_DEBUG3
    // Called with resource between releasing the lock and decommitting free extents' pages.
    void (*decommit_test_hook)(void* resource) noexcept = nullptr;
    // Called with resource between releasing the lock and committing a free extent's pages again.
    void (*recommit_test_hook)(void* resource) noexcept = nullptr;
#endif
    // Under multi_threaded, 1 while a thread holds the arena's lock.
    alignas(hardware_destructive_interference_size) u32 is_locked = 0;
    // The list of extents freed while another thread held the lock starts here, in 16-byte units from base, and is
    // empty at (u32)-1.
    u32 first_pending_extent = (u32)-1;
    // The list of pools whose needs_empty_slab_check is set starts here, as pool_pointer_index of resource.
    // It is empty at (u32)-1, and pools join it atomically.
    u32 first_pool_needing_empty_slab_check = (u32)-1;
    // Bytes of the slabs whose bit is set in their pool's emptied_slab_bitmap, including slabs reused since.
    usize emptied_slab_bytes = 0;

    explicit constexpr arena(const tunables& tunables) noexcept;
    ~arena() noexcept;
    fm_DISABLE_MOVE_COPY(arena);
};

constexpr arena::arena(const tunables& tunables) noexcept:
    bytes_until_superpages{tunables.bytes_until_superpages},
    arena_reservation_bytes{tunables.arena_reservation_bytes},
    freed_byte_decommit_threshold{tunables.freed_byte_decommit_threshold},
    emptied_slab_byte_reclaim_threshold{tunables.emptied_slab_byte_reclaim_threshold},
    uncoalesced_byte_coalesce_threshold{tunables.uncoalesced_byte_coalesce_threshold},
    min_committed_free_byte_high_watermark{tunables.min_committed_free_byte_high_watermark},
    min_decommitted_extent_bytes{tunables.min_decommitted_extent_bytes},
    committed_free_byte_high_watermark_fraction{tunables.committed_free_byte_high_watermark_fraction},
    committed_free_byte_low_watermark_fraction{tunables.committed_free_byte_low_watermark_fraction},
    thread_model{tunables.thread_model},
    decommit_policy{tunables.decommit_policy},
    decommit_delay_in_passes{tunables.decommit_delay_in_passes},
    is_free_superpage_kept_committed{tunables.is_free_superpage_kept_committed},
    is_free_extent_decommitted_lazily{tunables.is_free_extent_decommitted_lazily}
{
}

void reserve_arena_addr_range(arena& a);
// Returns the offset from a.base in 16-byte units of bytes at a multiple of alignment, in an extent whose
// pagemap entries hold slab, a slab index or array_extent_marker.
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
u32 allocate_extent(arena& a, u32 bytes, u32 alignment, u32 slab, u32 array_bytes = 0);
template<thread_model ThreadModel>
u32 allocate_extent(arena& a, u32 bytes, u32 alignment, u32 slab, u32 array_bytes = 0);
// Frees the extent that allocate_extent() returned first for. Any thread may call it under multi_threaded.
// There, freeing a slab never decommits free extents, and the caller calls decommit_free_extents_if_due().
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void deallocate_extent(arena& a, u32 first, u32 bytes, u32 slab, u32 array_bytes = 0);
template<thread_model ThreadModel>
void deallocate_extent(arena& a, u32 first, u32 bytes, u32 slab, u32 array_bytes = 0);
// Runs an automatic decommit pass when the arena's decommit_policy calls for one.
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void decommit_free_extents_if_due(arena& a);
template<thread_model ThreadModel>
void decommit_free_extents_if_due(arena& a);
template<thread_model ThreadModel, decommit_policy DecommitPolicy>
void release_unused_memory(arena& a);
#ifdef _WIN32
// Lets arenas commit large pages again after a failed MEM_LARGE_PAGES commit stopped them. Arenas reserved
// between the failure and this call keep small pages.
void reenable_large_pages();
// Returns false after a MEM_LARGE_PAGES commit failed, until the next reenable_large_pages().
bool is_large_page_commit_enabled();
// Returns GetLastError() of the MEM_LARGE_PAGES commit that made is_large_page_commit_enabled() false, else 0.
u32 large_page_commit_error();
#endif

} // namespace floormat::slab::detail
