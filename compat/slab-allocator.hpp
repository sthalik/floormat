#pragma once
#include "defs.hpp"
#include "integer-types.hpp"
#include "assert.hpp"
#include "spinlock.hpp"
#include "slab-arena.hpp"
#include "virtual-memory.hpp"
#include <array>
#include <bit>
#include <cstddef>
#include <new>
#include <version>
#include "guard-page-memory-resource.hpp"
#include <mg/Functions.h>

namespace floormat::slab::detail {

constexpr u64 num_buffers_per_slab(u64 buffer_bytes, u64 max_slab_bytes)
{
    return max_slab_bytes / buffer_bytes < 4096 ? max_slab_bytes / buffer_bytes : 4096;
}

// Returns the size of the largest buffers that pools hold.
constexpr u32 max_pool_buffer_bytes(const tunables& tunables)
{
    if (tunables.thread_model == thread_model::multi_threaded &&
        tunables.max_slab_bytes > tunables.max_slab_bytes_of_uncached_buffers)
        return tunables.max_slab_bytes_of_uncached_buffers;
    else
        return tunables.max_slab_bytes;
}

constexpr u64 num_buffers_per_slab(u64 buffer_bytes, const tunables& tunables)
{
    return num_buffers_per_slab(buffer_bytes, buffer_bytes > 8 << 10 ? max_pool_buffer_bytes(tunables)
                                                                     : tunables.max_slab_bytes);
}

// A power of two, so that the slow paths need few instantiations.
constexpr u32 num_bitmap_words_per_slab(u64 num_buffers_per_slab)
{
    return (u32)std::bit_ceil((num_buffers_per_slab + 63) / 64);
}

// Returns m for which (offset * m) >> 32 is offset / buffer_bytes, for multiples of buffer_bytes within a slab.
constexpr u64 buffer_index_multiplier(u64 buffer_bytes)
{
    return ((u64{1} << 32) + buffer_bytes - 1) / buffer_bytes;
}

constexpr u32 slab_ownership_record_bytes(u32 num_words)
{
    constexpr u32 line_bytes = (u32)hardware_destructive_interference_size;
    const u32 free_bitmap_bytes = num_words == 1 ? 16 : 16 + num_words * 8;
    const u32 remote_deallocation_bitmap_bytes = num_words == 1 ? 8 : 8 + num_words * 8;
    return (8 + free_bitmap_bytes + line_bytes - 1) / line_bytes * line_bytes +
           (8 + remote_deallocation_bitmap_bytes + line_bytes - 1) / line_bytes * line_bytes;
}

struct pool_constants
{
    static constexpr u32 max_nonfull_slab_bitmap_levels = 4, max_given_back_slab_bitmap_levels = 4;
    static constexpr u32 page_bytes = 4096;
    // Page offset of the pool object and of the free bitmaps. At 0, stores to the first
    // buffer of a page-aligned slab would delay loads of them on Intel CPUs (4K aliasing).
    static constexpr u32 header_page_offset = page_bytes / 2;
    // The pool object takes these bytes from header_page_offset in the pool's reservation.
    static constexpr u32 pool_object_bytes = hardware_destructive_interference_size <= 128 ? 1024 : 2048;
    // The nonfull slab bitmap ends at most this many bytes into the pool's reservation, for a 64 GiB arena.
    static constexpr u32 max_nonfull_slab_bitmap_end =
        header_page_offset + pool_object_bytes + ((1 << 18) + (1 << 12) + (1 << 6) + 1) * 8;
    // The given-back slab bitmap follows the nonfull one.
    // It is no larger, since a slab spans at least one pagemap unit.
    static constexpr u32 max_given_back_slab_bitmap_end =
        max_nonfull_slab_bitmap_end + ((1 << 18) + (1 << 12) + (1 << 6) + 1) * 8;
    // The emptied slab bitmap follows the given-back one and has as many levels.
    static constexpr u32 max_emptied_slab_bitmap_end =
        max_given_back_slab_bitmap_end + ((1 << 18) + (1 << 12) + (1 << 6) + 1) * 8;

    u32 buffer_bytes = 0, buffer_align = 0, num_buffers_per_slab = 0, num_bitmap_words_per_slab = 0;
    u32 buffer_index_multiplier = 0;
    u32 slab_bytes = 0, max_slabs = 0, num_nonfull_slab_bitmap_levels = 0, num_given_back_slab_bitmap_levels = 0;
    u32 first_slab_bytes = 0, num_buffers_in_first_slab = 0;
    // In u64 words from the start of the pool's reservation. In each bitmap level 0 lies last.
    u32 nonfull_slab_bitmap_level_offset[max_nonfull_slab_bitmap_levels] = {};
    u32 given_back_slab_bitmap_level_offset[max_given_back_slab_bitmap_levels] = {};
    u32 emptied_slab_bitmap_level_offset[max_given_back_slab_bitmap_levels] = {};
    u32 free_bitmap_bytes = 0, free_bitmap_offset = 0;
    // Offset of slab 0's slab_ownership_record in the pool's reservation, or 0 under single_threaded.
    u32 ownership_record_offset = 0;
    u32 max_kept_empty_owned_slabs = 0;
    usize header_reservation_bytes = 0;
    bool is_slab_of_last_deallocation_cached = true;
    bool is_empty_slab_given_back = false;

    constexpr pool_constants(usize size, usize alignment, const tunables& tunables);
};

constexpr pool_constants::pool_constants(usize size, usize alignment, const tunables& tunables):
    is_slab_of_last_deallocation_cached{tunables.is_slab_of_last_deallocation_cached},
    is_empty_slab_given_back{tunables.is_empty_slab_given_back}
{
    auto to_u32 = [](u64 x) {
        fm_assert(x <= (u32)-1);
        return (u32)x;
    };
    auto round_up = [](u64 x, u64 multiple) { return (x + multiple - 1) / multiple * multiple; };
    fm_assert((alignment & (alignment - 1)) == 0 && alignment <= 8192);
    fm_assert(size <= max_pool_buffer_bytes(tunables));
    const u64 align = alignment < 16 ? 16 : alignment;
    const u64 bytes = round_up(size ? size : 1, align);
    fm_assert(bytes <= max_pool_buffer_bytes(tunables));
    buffer_bytes = to_u32(bytes);
    buffer_index_multiplier = to_u32(detail::buffer_index_multiplier(bytes));
    buffer_align = to_u32(align);
    const u64 num_buffers = detail::num_buffers_per_slab(bytes, tunables);
    num_buffers_per_slab = to_u32(num_buffers);
    num_bitmap_words_per_slab = detail::num_bitmap_words_per_slab(num_buffers);
    slab_bytes = to_u32(num_buffers * bytes);
    fm_assert(slab_bytes >= arena::bytes_per_pagemap_entry);
    const u64 first_num_buffers = tunables.max_first_slab_bytes / bytes;
    num_buffers_in_first_slab = to_u32(first_num_buffers < 1 ? 1 :
                                      first_num_buffers < num_buffers ? first_num_buffers : num_buffers);
    first_slab_bytes = to_u32(num_buffers_in_first_slab * bytes);
    fm_assert(first_slab_bytes >= arena::bytes_per_pagemap_entry);

    // Offsets in 16-byte units must fit a u32.
    constexpr u64 max_arena_bytes = (u64{1} << 36) - 16;
    const u64 arena_bytes = Math::min((u64)tunables.arena_reservation_bytes, max_arena_bytes);
    max_slabs = to_u32((arena_bytes - first_slab_bytes) / slab_bytes + 1);
    fm_assert(max_slabs > 0 && max_slabs <= arena::array_extent_size_high_bit_marker);

    u64 level_words[max_nonfull_slab_bitmap_levels] = {};
    u64 words = tunables.arena_reservation_bytes / arena::bytes_per_pagemap_entry;
    do
    {
        fm_assert(num_nonfull_slab_bitmap_levels < max_nonfull_slab_bitmap_levels);
        words = (words + 63) / 64;
        level_words[num_nonfull_slab_bitmap_levels++] = words;
    }
    while (words > 1);
    u64 offset = (header_page_offset + pool_object_bytes) / sizeof(u64);
    for (u32 i = num_nonfull_slab_bitmap_levels; i-- > 0; )
    {
        nonfull_slab_bitmap_level_offset[i] = to_u32(offset);
        offset += level_words[i];
    }
    offset *= sizeof(u64);
    fm_assert(offset <= max_nonfull_slab_bitmap_end);

    u64 given_back_level_words[max_given_back_slab_bitmap_levels] = {};
    words = max_slabs;
    do
    {
        fm_assert(num_given_back_slab_bitmap_levels < max_given_back_slab_bitmap_levels);
        words = (words + 63) / 64;
        given_back_level_words[num_given_back_slab_bitmap_levels++] = words;
    }
    while (words > 1);
    for (u32 i = num_given_back_slab_bitmap_levels; i-- > 0; )
    {
        given_back_slab_bitmap_level_offset[i] = to_u32(offset / sizeof(u64));
        offset += given_back_level_words[i] * sizeof(u64);
    }
    fm_assert(offset <= max_given_back_slab_bitmap_end);
    for (u32 i = num_given_back_slab_bitmap_levels; i-- > 0; )
    {
        emptied_slab_bitmap_level_offset[i] = to_u32(offset / sizeof(u64));
        offset += given_back_level_words[i] * sizeof(u64);
    }
    fm_assert(offset <= max_emptied_slab_bitmap_end);

    free_bitmap_bytes = num_bitmap_words_per_slab == 1 ? 16 : 16 + num_bitmap_words_per_slab * 8;
    free_bitmap_offset = to_u32(round_up(offset, page_bytes) + header_page_offset);
    offset = round_up(free_bitmap_offset + u64{max_slabs} * free_bitmap_bytes, page_bytes);
    if (tunables.thread_model == thread_model::multi_threaded)
    {
        ownership_record_offset = to_u32(offset + header_page_offset);
        offset = round_up(ownership_record_offset +
                          u64{max_slabs} * slab_ownership_record_bytes(num_bitmap_words_per_slab), page_bytes);
        max_kept_empty_owned_slabs = tunables.max_kept_empty_owned_slab_bytes / slab_bytes;
    }
    fm_assert(offset <= (usize)-1);
    header_reservation_bytes = (usize)offset;
}

constexpr inline u32 max_array_size_class_bytes = 32 << 10;

// Returns the smallest of jemalloc's size classes holding bytes, rounded up to a multiple of alignment and of 16.
constexpr usize array_size_class_bytes(usize bytes, usize alignment)
{
    fm_assert(bytes <= max_array_size_class_bytes);
    usize spacing = 16;
    while (spacing * 8 < bytes)
        spacing *= 2;
    const usize class_bytes = ((bytes ? bytes : 1) + spacing - 1) / spacing * spacing;
    const usize align = alignment < 16 ? 16 : alignment;
    return (class_bytes + align - 1) / align * align;
}

// Entry (bytes + 15) / 16 is array_size_class_bytes(bytes, 16) / 16 - 1.
constexpr inline std::array<u16, max_array_size_class_bytes / 16 + 1> array_size_class_indexes = [] {
    std::array<u16, max_array_size_class_bytes / 16 + 1> ret = {};
    for (u32 i = 0; i < ret.size(); i++)
    {
        const u32 index = (u32)(array_size_class_bytes(i * 16, 16) / 16 - 1);
        fm_assert(index <= (u16)-1);
        fm_assert(index < max_array_size_class_bytes / 16);
        ret[i] = (u16)index;
    }
    return ret;
}();

// Bit i of words is set when the slab's buffer i is free, and bit w of summary when words[w] is nonzero.
template<u32 NumWords>
struct slab_free_bitmap
{
    // In 16-byte units from the arena's base, or (u32)-1 after the slab went back to the arena.
    u32 first_buffer_offset;
    u32 num_allocated_buffers;
    u64 summary;
    u64 words[NumWords];
};

template<>
struct slab_free_bitmap<1>
{
    u32 first_buffer_offset;
    alignas(8) u64 words[1];
};

// pool_constants computes free_bitmap_bytes as these sizes.
static_assert(sizeof(slab_free_bitmap<1>) == 16 && sizeof(slab_free_bitmap<2>) == 16 + 2 * 8);

// Bit i of words is set when a thread freed buffer i into a slab another thread owned, after the slab's owner last
// collected such buffers. Bit w of summary is set when words[w] may be nonzero.
template<u32 NumWords>
struct remote_deallocation_bitmap
{
    alignas(8) u64 summary;
    u64 words[NumWords];
};

template<>
struct remote_deallocation_bitmap<1>
{
    alignas(8) u64 words[1];
};

// Values of slab_ownership_record::owner other than the owning thread's thread_cache::slab_owner_id. A slab whose
// owner released it full has no_owner. The pool's lock guards a slab owned_by_pool.
constexpr inline u32 no_owner = 0, owned_by_pool = 1;
// Set in an owning thread's owner word by threads that freed buffers into its slab, so the owner collects them.
constexpr inline u32 has_remote_deallocations_bit = 1u << 31;

// Element k of pool_state::ownership_records, under thread-owned slabs.
template<u32 NumWords>
struct slab_ownership_record
{
    // Links of the owning thread's list of its slabs other than its current one.
    alignas(hardware_destructive_interference_size) u32 next_owned_slab;
    u32 prev_owned_slab;
    // The slab's free buffers while a thread owns it or it has no_owner.
    // The pool's free bitmap shows it full then.
    slab_free_bitmap<NumWords> free_bitmap;
    alignas(hardware_destructive_interference_size) u32 owner;
    // Copied from the pool's slab_free_bitmap, since deallocations read owner's cache line anyway.
    u32 first_buffer_offset;
    remote_deallocation_bitmap<NumWords> remote_deallocations;
};

static_assert(sizeof(slab_ownership_record<1>) == slab_ownership_record_bytes(1) &&
              sizeof(slab_ownership_record<2>) == slab_ownership_record_bytes(2) &&
              sizeof(slab_ownership_record<64>) == slab_ownership_record_bytes(64));

template<thread_model ThreadModel> struct pool_state;
template<thread_model ThreadModel> struct pool;

// After this many consecutive frees outside the cached slab, deallocate() stops caching the slab it frees into,
// because the check for that slab mispredicts when frees come in random order.
constexpr inline u32 max_consecutive_slab_misses = 4;
// After that, it caches one again when its pool's count of deallocations is a multiple of this.
constexpr inline u32 num_deallocations_between_caching_retries = 256;

struct alignas(64) small_array_cache
{
    // Entries of memory_resource::_cached_arrays per small_array_cache. A power of two, so that
    // next_freed_array_index alone shows whether no array or max_cached_buffers arrays are cached.
    static constexpr u32 num_cached_buffer_entries = 64, max_cached_buffers = num_cached_buffer_entries - 1;
    // The most buffers one refill_cached_buffers() call takes from a slab, the one it returns included.
    static constexpr u32 max_buffers_per_refill = 32;

    // Called when no buffer is cached. Until the pool exists, it creates the pool.
    char* (*allocate_array_buffer)(small_array_cache&, usize bytes) noexcept = nullptr;
    // Called when max_cached_buffers buffers are cached.
    void (*deallocate_array_buffer)(small_array_cache&, void* p) noexcept = nullptr;
    union
    {
        // The memory_resource. Active until the pool exists.
        void* resource = nullptr;
        detail::pool<thread_model::single_threaded>* pool;
    };
    // The slab the last free through one of the pool's caches went to. Its bytes are 0 before the first free and
    // after that slab went back to the arena.
    char* first_buffer_address_of_last_deallocation = nullptr;
    void* free_bitmap_of_last_deallocation = nullptr;
    u32 slab_of_last_deallocation = (u32)-1;
    u32 slab_bytes_of_last_deallocation = 0;
    // Freed arrays and refill_cached_buffers()'s buffers. allocate_array() returns the last one first. Their free
    // bitmaps show them allocated.
    void** cached_buffers = nullptr;
    // Where in memory_resource::_cached_arrays the next freed array goes. While none is cached, it's a multiple of
    // num_cached_buffer_entries.
    u32 next_freed_array_index = 0;
};
// Finding the small_array_cache for a byte count takes more instructions unless this is a power of two up to 128.
static_assert(sizeof(small_array_cache) == 64);
static_assert(std::has_single_bit(small_array_cache::num_cached_buffer_entries) &&
              small_array_cache::max_buffers_per_refill <= small_array_cache::num_cached_buffer_entries);

// Pools of arrays above max_bytes_per_cached_array cache none.
constexpr inline u32 max_cached_array_bytes_per_pool = 16 << 10, max_bytes_per_cached_array = 8 << 10;

// Returns how many freed arrays of more than 512 bytes a pool with buffers of buffer_bytes caches.
constexpr u32 num_cacheable_arrays(u32 buffer_bytes)
{
    return buffer_bytes <= max_bytes_per_cached_array ? max_cached_array_bytes_per_pool / buffer_bytes : 0;
}

template<>
struct pool_state<thread_model::single_threaded>
{
    char* arena_base = nullptr;
    const u32* pagemap = nullptr;
    detail::arena* arena = nullptr;
    u32 num_slabs_created = 0;
    u32 pool_pointer_index = 0;
    // 1 from when the pool joins the list at arena::first_pool_needing_empty_slab_check until the empty slab check
    // that took it off clears it.
    u8 needs_empty_slab_check = 0;
    // Valid while the pool is on the list that starts at arena::first_pool_needing_empty_slab_check.
    u32 next_pool_needing_empty_slab_check = (u32)-1;
    void* free_bitmaps = nullptr;
    // Free bitmap and first buffer's address of the lowest slab with a free buffer, or nullptr when none has one.
    void* free_bitmap_of_lowest_nonfull_slab = nullptr;
    char* first_buffer_address_of_lowest_nonfull_slab = nullptr;
    // That slab's bit in nonfull_slab_bitmap, or (u32)-1.
    u32 lowest_nonfull_slab_unit = (u32)-1;
    // Buffers ever allocated. Without slabs, those allocated now.
    u32 num_allocations = 0;
    u32 num_given_back_slabs = 0;
    // The slab the pool kept when all its buffers were last free, or (u32)-1. It may have lost a buffer since.
    u32 kept_empty_slab = (u32)-1;
    // The slab deallocate() last cached, its first buffer's address and its bytes.
    // The bytes are 0 while no slab is cached.
    u32 slab_of_last_deallocation = (u32)-1;
    u32 slab_bytes_of_last_deallocation = 0;
    char* first_buffer_address_of_last_deallocation = nullptr;
    // The resource's caches freeing into this pool, which give_back_slab() clears of a given-back slab.
    small_array_cache* small_array_caches = nullptr;
    u32 num_small_array_caches = 0;
    // Buffers ever freed. Without slabs, 0.
    u32 num_deallocations = 0;
    // num_deallocations right after the last miss, a free outside the cached slab. A higher num_deallocations
    // means a later free in that slab, unless caching has stopped.
    u32 num_deallocations_at_last_slab_miss = 0;
    // Consecutive misses, up to max_consecutive_slab_misses. At that many, deallocate() has stopped caching.
    u8 num_consecutive_slab_misses = 0;
    // Bit k of level 0 is set when slab k emptied after the pool last gave back its empty slabs.
    // The slab may have lost a buffer since.
    u64* emptied_slab_bitmap[pool_constants::max_given_back_slab_bitmap_levels] = {};
    // A slab's bit in level 0 is the first pagemap unit starting inside it, set when the slab has a free buffer.
    // Bit w of level i + 1 is set when word w of level i is nonzero.
    u64* nonfull_slab_bitmap[pool_constants::max_nonfull_slab_bitmap_levels] = {};
    // Bit k of level 0 is set when slab k went back to the arena and index k names no slab.
    u64* given_back_slab_bitmap[pool_constants::max_given_back_slab_bitmap_levels] = {};
    // Bit i is set when page i of header_memory is committed. Covers the pages of the slab bitmaps.
    alignas(8) u64 committed_slab_bitmap_pages[(pool_constants::max_emptied_slab_bitmap_end + 4095) / 4096 / 64 + 1] = {};
    // With an arena, holds the pool object, the free bitmaps and the slab bitmaps.
    virtual_memory header_memory;
    u32 num_cached_arrays = 0;
    // Above 0 only in a pool of arrays above 512 bytes aligned to at most 16.
    u32 max_cached_arrays = 0;
    // Freed arrays that allocate_array() returns next, last freed first. Their free bitmaps show them allocated.
    void* cached_arrays[num_cacheable_arrays(512)] = {};
};

// Returns true when deallocate() has to cache the slab of a buffer outside the cached one.
constexpr bool is_slab_caching_active(const pool_state<thread_model::single_threaded>& s)
{
    return s.num_consecutive_slab_misses != max_consecutive_slab_misses ||
           s.num_deallocations % num_deallocations_between_caching_retries == 0;
}

struct thread_cache;
struct thread_cache_bin;

template<>
struct alignas(hardware_destructive_interference_size) pool_state<thread_model::multi_threaded>
{
    char* arena_base = nullptr;
    const u32* pagemap = nullptr;
    detail::arena* arena = nullptr;
    u32 num_slabs_created = 0;
    u32 pool_pointer_index = 0;
    // Index of the pool's bin in every thread's thread_cache::bins. A pool created after this one's destruction
    // may reuse it.
    u32 thread_cache_key = (u32)-1;
    // Slabs created so far, reused indexes included, modulo 2^32. Written only with the pool locked.
    u32 num_slab_creations = 0;
    void* ownership_records = nullptr;
    // The live pool with the next higher thread_cache_key. Read and written only under thread_cache_lock.
    pool_state* next_pool_by_thread_cache_key = nullptr;

    alignas(hardware_destructive_interference_size) u32 is_locked = 0;
    // Read and written only with the pool locked.
    u8 needs_empty_slab_check = 0;
    // Set when a slab goes back to the arena under the pool's lock, so that unlock_pool() decommits free extents
    // after releasing the lock.
    u8 needs_decommit_check = 0;
    u32 next_pool_needing_empty_slab_check = (u32)-1;
    // Times a thread took a slab from the pool, modulo 2^32. Written only with the pool locked.
    u32 num_slab_adoptions = 0;
    // Read and written only under thread_cache_lock.
    thread_cache_bin* first_thread_cache_bin = nullptr;

    alignas(hardware_destructive_interference_size) void* free_bitmaps = nullptr;
    u32 lowest_nonfull_slab = (u32)-1;
    u32 lowest_nonfull_slab_unit = 0;
    u32 is_slab_creation_in_progress = 0;
    u32 num_allocated_buffers = 0;
    u32 num_given_back_slabs = 0;
    u32 kept_empty_slab = (u32)-1;
    u64* emptied_slab_bitmap[pool_constants::max_given_back_slab_bitmap_levels] = {};
    u64* nonfull_slab_bitmap[pool_constants::max_nonfull_slab_bitmap_levels] = {};
    u64* given_back_slab_bitmap[pool_constants::max_given_back_slab_bitmap_levels] = {};
    alignas(8) u64 committed_slab_bitmap_pages[(pool_constants::max_emptied_slab_bitmap_end + 4095) / 4096 / 64 + 1] = {};
    // With an arena, holds the pool object, the free bitmaps and the slab bitmaps.
    virtual_memory header_memory;
};

template<thread_model ThreadModel>
struct pool
{
    // Null in a pool without slabs.
    char* (*allocate_array_buffer)(pool&, usize bytes) noexcept = nullptr;
    void (*deallocate_array_buffer)(pool&, void* p) noexcept = nullptr;
    pool_constants P;
    pool_state<ThreadModel> s;

    explicit pool(const pool_constants& P) noexcept;
};

// A bin holds at most max_thread_cache_buffers buffers of at most max_thread_cache_bytes in total.
constexpr inline u32 max_thread_cache_buffers = 64, max_thread_cache_bytes = 16 << 10;

// Returns how many buffers a thread caches in its bin for a pool of buffer_bytes, or 0 when it caches none.
constexpr u32 thread_cache_bin_capacity(u32 buffer_bytes)
{
    const u32 num_buffers_in_max_bytes = max_thread_cache_bytes / buffer_bytes;
    const u32 capacity =
        num_buffers_in_max_bytes < max_thread_cache_buffers ? num_buffers_in_max_bytes : max_thread_cache_buffers;
    // A bin of one buffer would be flushed on each free after the first.
    return capacity >= 2 ? capacity : 0;
}
// num_buffers_per_slab() gives buffers that no thread caches smaller slabs.
static_assert(thread_cache_bin_capacity(8 << 10) > 0 && thread_cache_bin_capacity((8 << 10) + 16) == 0);

// One thread's slabs of one pool with thread-owned slabs.
struct owned_slab_state
{
    // The slab the thread allocates from, which has a free buffer, or nullptr and (u32)-1.
    void* current_slab_record;
    char* first_buffer_address_of_current_slab;
    u32 current_slab;
    // Head of the list of the thread's other slabs, each with a free buffer, or (u32)-1.
    u32 first_owned_slab;
    // A slab the thread recently freed into while owning it. Its bytes are 0 once the thread no longer owns it.
    void* record_of_last_deallocation;
    char* first_buffer_address_of_last_deallocation;
    u32 slab_of_last_deallocation;
    u32 slab_bytes_of_last_deallocation;
    // Buffers the thread allocated minus those it freed without the pool's lock, modulo 2^32. Stored with relaxed
    // atomic stores, since num_allocated_buffers_with_thread_owned_slabs() reads it from other threads.
    u32 net_allocated_buffers;
    // Slabs on the list that the thread's own frees emptied, at most pool_constants::max_kept_empty_owned_slabs.
    u32 num_kept_empty_slabs;
    u32 num_listed_slabs;
    // Slabs that became the current one since the list last went to the pool.
    u32 num_slabs_chosen_since_last_return;
    // pool_state::num_slab_creations and num_slab_adoptions when the list last went to the pool or was found
    // empty. Once they differ, other threads have needed slabs.
    u32 num_slab_creations_at_last_return;
    u32 num_slab_adoptions_at_last_return;
};

// One thread's free buffers of one pool, which that thread alone allocates and frees.
struct thread_cache_bin
{
    detail::pool<thread_model::multi_threaded>* pool = nullptr;
    thread_cache* cache = nullptr;
    u32 num_buffers = 0;
    u32 capacity = 0;
    thread_cache_bin* prev_of_pool = nullptr;
    thread_cache_bin* next_of_pool = nullptr;
    // Set under thread_cache_lock once the exiting thread frees the bin, which only that thread then unlinks.
    bool is_thread_exiting = false;
    void* buffers[max_thread_cache_buffers];
    owned_slab_state owned_slabs;
};

struct thread_cache
{
    // Indexed by pool_state::thread_cache_key. Written only under thread_cache_lock, because destroying a pool
    // clears its entry in every thread's array.
    thread_cache_bin** bins = nullptr;
    u32 num_bins = 0;
    // The thread's value in the owner words of its slabs, never given to another thread, or 0 before its first bin
    // for a pool with thread-owned slabs.
    u32 slab_owner_id = 0;
    // True once thread exit freed the thread's cached buffers. Destructors of thread_local objects that run later
    // allocate and free without the cache.
    bool is_shutting_down = false;
};

extern constinit thread_local thread_cache current_thread_cache;

// Returns the calling thread's bin for pool, which it creates empty when missing, or nullptr when
// thread_cache::is_shutting_down is set.
thread_cache_bin* find_or_create_thread_cache_bin(pool<thread_model::multi_threaded>& pool) noexcept;
// Returns a buffer from the calling thread's slabs, after filling up to half of bin, rounded up, from its slab.
// bin is the thread's empty bin for pool, or null when it has none. No slab is taken only to fill the bin.
char* refill_thread_cache_bin(pool<thread_model::multi_threaded>& pool, thread_cache_bin* bin) noexcept;
// Puts p in bin, which may be null as above, or frees p when the thread caches no buffers of pool.
// A full bin first frees its older half, rounded up. Each buffer goes to its slab, whichever thread owns it.
void push_to_thread_cache_bin_slowpath(pool<thread_model::multi_threaded>& pool, void* p,
                                       thread_cache_bin* bin) noexcept;
// Frees the buffers in bin, the calling thread's bin for pool, into their slabs.
void free_buffers_of_thread_cache_bin(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept;
// Deletes every thread's bin for pool after freeing its buffers. Other threads may only exit meanwhile.
void delete_thread_cache_bins(pool<thread_model::multi_threaded>& pool) noexcept;
// Moves the calling thread's empty slabs to pool, after collecting the buffers other threads freed into them.
void return_empty_owned_slabs_to_pool(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept;
// Moves all of the calling thread's slabs to pool, so other threads can give them back once they empty.
void return_owned_slabs_to_pool(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept;
u32 num_allocated_buffers_with_thread_owned_slabs(pool<thread_model::multi_threaded>& pool) noexcept;

// Frees the arrays cached by the pool and its small array caches into their slabs.
void free_cached_arrays(pool<thread_model::single_threaded>& pool) noexcept;

// Returns true when the pagemap entries below a.bump_offset may exceed the CPU's L2 cache.
constexpr bool has_pagemap_exceeding_l2_cache(const arena& a)
{
    constexpr u32 max_entries_in_l2_cache = (512 << 10) / sizeof(u32);
    return a.bump_offset / (arena::bytes_per_pagemap_entry / 16) > max_entries_in_l2_cache;
}

// When an array cache of the pool is full and its oldest array is far from p, frees the older half of it after
// prefetching what freeing them and p reads and writes. The caller frees p.
template<u32 NumWords>
void prefetch_and_free_first_cached_arrays(const pool_constants& P, pool_state<thread_model::single_threaded>& s,
                                           void* p) noexcept;

// Frees the arrays cached by the pool and its small array caches, and creates a slab when there were none.
// No slab of the pool may have a free buffer.
template<u32 NumWords>
void create_nonfull_slab(const pool_constants& P, pool_state<thread_model::single_threaded>& s);
// The caller holds the pool's lock. Slow memory operations temporarily release it.
template<u32 NumWords>
u32 find_or_create_nonfull_slab(const pool_constants& P, pool_state<thread_model::multi_threaded>& s);
// Spins while another thread holds the pool's lock.
void lock_pool(pool_state<thread_model::multi_threaded>& s) noexcept;
[[nodiscard]] bool try_lock_pool(pool_state<thread_model::multi_threaded>& s) noexcept;
// The caller holds no arena lock, since unlock_pool() may decommit free extents after releasing the pool's lock.
void unlock_pool(pool_state<thread_model::multi_threaded>& s) noexcept;
// Every buffer of slab must be free in its free bitmap.
template<u32 NumWords, thread_model ThreadModel>
void maybe_give_back_empty_slab(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab);
// Gives back the slabs of s.emptied_slab_bitmap that are still empty. The caller holds the pool's lock.
template<thread_model ThreadModel> void give_back_empty_slabs(const pool_constants& P, pool_state<ThreadModel>& s);
template<thread_model ThreadModel>
[[fm_noinline]]
void add_to_nonfull_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab, u32 unit);
template<thread_model ThreadModel>
void remove_from_nonfull_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 unit);
template<thread_model ThreadModel>
void add_to_emptied_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab);
// With a null arena the pool holds no slab and comes from operator new, and callers change
// num_allocated_buffers_without_slabs() atomically.
template<thread_model ThreadModel> pool<ThreadModel>* create_pool(const pool_constants& P, arena* arena);
// Every buffer of the pool must be deallocated.
template<thread_model ThreadModel> void destroy_pool(pool<ThreadModel>* pool) noexcept;
// Returns a mapping of its own holding bytes at a multiple of alignment.
// Objects and arrays above Tunables.max_array_extent_bytes are large.
[[nodiscard]] void* allocate_large_buffer(usize bytes, usize alignment) noexcept;
void deallocate_large_buffer(void* p, usize bytes) noexcept;
#ifndef FM_NO_DEBUG3
struct allocation_record
{
    // The buffer's pool, or its memory_resource when it has none.
    void* owner;
    // Both are 0 for a buffer of a slab, since any arguments selecting its pool may free it.
    u64 bytes : 58, alignment_shift : 6;
};

// Aborts when a buffer is already allocated at p.
void add_allocation_record(const void* p, const allocation_record& record) noexcept;
// Both abort unless this very buffer is allocated at p.
void remove_allocation_record(const void* p, const allocation_record& record) noexcept;
void check_allocation_record(const void* p, const allocation_record& record) noexcept;
#endif

#ifndef FM_NO_DEBUG3
// Sets calling_thread_id to the calling thread's id while it lives, and aborts when another thread's check set it.
// A thread may nest checks, as with Chromium's ThreadCollisionWarner::ScopedRecursiveCheck.
class thread_collision_check
{
    u64& _calling_thread_id;
    // True inside another check on the same thread, which resets the id instead.
    bool _is_nested;

public:
    explicit thread_collision_check(u64& calling_thread_id) noexcept;
    ~thread_collision_check() noexcept;
    thread_collision_check(const thread_collision_check&) = delete;
    thread_collision_check& operator=(const thread_collision_check&) = delete;
};
#endif
struct no_thread_collision_check {};
struct no_guard_page_memory_resource {};
struct no_small_array_caches {};
struct no_cached_arrays {};

constexpr inline u32 max_pool_per_type_indexes = 1 << 16;
template<typename T> inline u32 pool_per_type_index = (u32)-1;
template<u32 N> constinit inline void* null_pool_pointers[N] = {};
u32 find_or_assign_pool_per_type_index(u32& index, StringView type_name) noexcept;

} // namespace floormat::slab::detail

namespace floormat::slab {

template<typename T, typename Resource> class std_allocator;
template<typename T, typename Resource> class allocator;

// TODO: convert between a buffer's address and its u32 index, so callers can store 4-byte references.
template<typename Tag, tunables Tunables = tunables{}>
class memory_resource final
{
    template<typename T, typename Resource> friend class std_allocator;
    template<typename T, typename Resource> friend class allocator;

    static constexpr bool is_multi_threaded = Tunables.thread_model == thread_model::multi_threaded;
    static constexpr bool has_slabs = Tunables.buffer_source == buffer_source::slabs;
    static constexpr bool has_thread_cache = is_multi_threaded && has_slabs;
    static constexpr bool has_array_caches =
        !is_multi_threaded && has_slabs && Tunables.is_slab_of_last_deallocation_cached;
    template<typename T> static constexpr bool has_own_pool = Tunables.has_pool_per_type && !std::is_void_v<T>;
    using pool_type = detail::pool<Tunables.thread_model>;

    static constexpr u32 first_size_class_index(u32 alignment_shift);
    static constexpr u32 pool_pointers_per_page = 4096 / (u32)sizeof(void*);
    static constexpr u32 num_pool_pointer_copies = 32;

    pool_type* find_pool(u32 index) const noexcept;
    // Clang 23 drops attributes from member definitions after the class's instantiation, and GCC 16 from members
    // that aren't member templates. https://github.com/llvm/llvm-project/issues/20160
    // Returns find_pool(index) for an index below num_pool_pointers_committed_at_reservation.
    [[fm_always_inline]] pool_type* find_size_class_pool(u32 index) const noexcept;
    // Returns the pool of the array size class holding bytes, or nullptr before its creation.
    // The bytes must be at most num_pool_pointer_copies * 16.
    [[fm_always_inline]] pool_type* find_array_size_class_pool(usize bytes) const noexcept;
    template<usize Size, usize Align, typename T> pool_type* find_pool() const noexcept;
    [[fm_noinline]] pool_type* find_or_create_pool(u32 index, usize bytes, usize alignment) noexcept;
    template<usize Size, usize Align, typename T> pool_type* find_or_create_pool() noexcept;
    // Returns the pool pointers, reserving them at the first call.
    void** reserve_pool_pointers() noexcept;
    void commit_pool_pointer_pages(u32 first_page, u32 end_page) noexcept;
    u64 load_committed_pool_pointer_pages(u32 word) const noexcept;
    // Calls f with each pool created, reading only committed pages of _pool_pointer_memory.
    template<typename F> void for_each_pool(F&& f) const noexcept;
    // Stored in arena::give_back_empty_slabs. Pools whose lock is held keep their empty slabs.
    static void give_back_empty_slabs_of_pools(void* resource) noexcept;
    // Stored in arena::give_back_empty_slabs_of_all_pools.
    static void give_back_empty_slabs_of_all_pools(void* resource, bool should_wait_for_held_locks) noexcept;
    // The pool is null for a buffer that belongs to none.
    [[nodiscard]] void* allocate_without_slabs(pool_type* pool, usize bytes, usize alignment) noexcept;
    template<usize Align> [[fm_noinline]] [[nodiscard]] void* allocate_array_fastpath(usize bytes) noexcept;
    template<usize Align> [[fm_noinline]] void deallocate_array_fastpath(void* p, usize bytes) noexcept;
    template<usize Align> [[fm_noinline]] [[nodiscard]] void* allocate_array_slowpath(usize bytes) noexcept;
    template<usize Align> [[fm_noinline]] void deallocate_array_slowpath(void* p, usize bytes) noexcept;
    // Return the functions a pool whose slabs have NumWords bitmap words calls through its pointers.
    // A nonzero BufferBytes must be the pool's buffer_bytes.
    template<u32 NumWords, u32 BufferBytes = 0> static constexpr auto allocate_array_buffer_function();
    template<u32 NumWords, u32 BufferBytes = 0> static constexpr auto deallocate_array_buffer_function();
    void deallocate_without_slabs(pool_type* pool, void* p, usize bytes, usize alignment) noexcept;
    // Returns the calling thread's bin for pool, or nullptr when it has none.
    [[fm_always_inline]] static detail::thread_cache_bin* find_thread_cache_bin(pool_type& pool) noexcept;
    [[fm_always_inline]] static char* allocate_buffer_with_thread_cache(pool_type& pool, usize bytes) noexcept;
    [[fm_always_inline]] static void deallocate_buffer_with_thread_cache(pool_type& pool, void* p) noexcept;
    // With thread-owned slabs, the calling thread's empty slabs of pool then go to the pool.
    [[fm_always_inline]] static void free_cached_buffers_of_calling_thread(pool_type& pool) noexcept;
    // Returns a cached buffer or one from the cache's pool.
    [[fm_always_inline]] char* allocate_small_array(detail::small_array_cache& cache, usize bytes) noexcept;
    // Stored in small_array_cache::allocate_array_buffer until the cache's pool exists.
    static char* create_pool_and_allocate_array_buffer(detail::small_array_cache& cache, usize bytes) noexcept;
    // Caches p, or frees it into its slab.
    [[fm_always_inline]] void deallocate_small_array(detail::small_array_cache& cache, void* p) noexcept;
    // Under single_threaded and only in Debug, asserts while the result lives that no other thread is inside
    // a call of the resource.
    auto check_thread_collision() noexcept;
#ifndef FM_NO_DEBUG3
    detail::allocation_record make_allocation_record(pool_type* pool, usize bytes, usize alignment) noexcept;
    template<usize Align> pool_type* find_array_pool(usize bytes) const noexcept;
#endif
    // Only Debug records the allocated buffers. The last three abort unless the buffer at p is allocated and
    // the other arguments match its allocation. A null pool means the buffer has none.
    [[fm_always_inline]] void mark_buffer_allocated(const void* p, pool_type* pool, usize bytes,
                                                    usize alignment) noexcept;
    template<usize Align> [[fm_always_inline]] void mark_array_allocated(const void* p, usize bytes) noexcept;
    [[fm_always_inline]] void mark_buffer_freed(const void* p, pool_type* pool, usize bytes,
                                                usize alignment) noexcept;
    template<usize Align> [[fm_always_inline]] void mark_array_freed(const void* p, usize bytes) noexcept;
    template<usize Size, usize Align, typename T>
    [[fm_always_inline]] void check_object_allocated(const void* p) noexcept;
    // Frees the extents that threads left for the arena's lock holder, or waits until it has freed them.
    // Until then, num_allocated_array_extents counts them.
    void free_pending_extents() noexcept;

    detail::arena _arena{Tunables};
    // A pool_type* per size_class_index(), then one per pool_per_type_index value, or null_pool_pointers
    // before the first pool's creation. Each is null before its pool's creation, once its page is committed.
    void* _pools = detail::null_pool_pointers<num_pool_pointers_committed_at_reservation>;
    // The first entries of _pools, for size classes up to 512 bytes, which find_size_class_pool() reads from here
    // with one load.
    void* _pool_pointer_copies[num_pool_pointer_copies] = {};
    // Entry (bytes + 15) / 16 holds find_array_size_class_pool(bytes). It skips the array_size_class_indexes
    // load, which a size computed from the freed pointer would wait for.
    void* _array_size_class_pools[num_pool_pointer_copies + 1] = {};
    // Entry (bytes + 15) / 16 frees arrays of those bytes and caches some for allocate_array(). Its slab of last
    // deallocation lets the free find the free bitmap without loading the pool pointer first.
    [[fm_no_unique_address]] std::conditional_t<has_array_caches,
                                            detail::small_array_cache[num_pool_pointer_copies + 1],
                                            detail::no_small_array_caches> _small_array_caches;
    // Holds the cached_buffers of every entry of _small_array_caches, one after another.
    [[fm_no_unique_address]] std::conditional_t<
        has_array_caches,
        void*[(num_pool_pointer_copies + 1) * detail::small_array_cache::num_cached_buffer_entries],
        detail::no_cached_arrays> _cached_arrays = {};
    u32 _is_pool_creation_in_progress = 0;
    virtual_memory _pool_pointer_memory;
    // Bit i is set when page i of _pool_pointer_memory is committed.
    alignas(8) u64 _committed_pool_pointer_pages[(first_size_class_index(14) +
                                                 (Tunables.has_pool_per_type ? detail::max_pool_per_type_indexes : 0) +
                                                 pool_pointers_per_page * 64 - 1) / (pool_pointers_per_page * 64)] = {};
    // Serves every request when Tunables.buffer_source is guard_pages.
    [[fm_no_unique_address]] std::conditional_t<Tunables.buffer_source == buffer_source::guard_pages,
                                            guard_page_memory_resource, detail::no_guard_page_memory_resource>
        _guard_page_resource;
    u32 _num_allocated_large_buffers = 0;
#ifndef FM_NO_DEBUG3
    // i386 SysV aligns a u64 member to 4 bytes, and 64-bit atomics need 8.
    alignas(8) u64 _calling_thread_id = 0;
#endif

public:
    static_assert(Tunables.arena_reservation_bytes <= u64{64} << 30 &&
                  Tunables.arena_reservation_bytes >= 1 << 20);
    static_assert((Tunables.arena_reservation_bytes & (Tunables.arena_reservation_bytes - 1)) == 0);
    static_assert(Tunables.max_slab_bytes >= 8192 && Tunables.max_slab_bytes <= 2 << 20 &&
                  Tunables.max_slab_bytes <= Tunables.arena_reservation_bytes);
    static_assert(Tunables.max_slab_bytes_of_uncached_buffers >= 8192);
    static_assert(Tunables.max_first_slab_bytes >= 8192 && Tunables.max_first_slab_bytes <= 2 << 20);
    static_assert(Tunables.max_array_extent_bytes >= Tunables.max_slab_bytes &&
                  Tunables.max_array_extent_bytes <= 32 << 20 &&
                  Tunables.max_array_extent_bytes <= Tunables.arena_reservation_bytes);
    static_assert(Tunables.bytes_until_superpages == slab::tunables::no_superpages ||
                  Tunables.bytes_until_superpages % (64 << 10) == 0);
    static_assert(Tunables.decommit_delay_in_passes <= detail::arena::max_decommit_delay_in_passes);

    static constexpr slab::tunables tunables = Tunables;
    // Clang and MSVC reject alignas above 8192 on Windows.
    static constexpr usize max_alignment = 8192;
    // Guard pages get the requested alignment, so a buffer whose size is a multiple of it ends at the guard page.
    // operator new keeps the 16-byte minimum that slabs give.
    template<usize Align> static constexpr usize min_buffer_alignment =
        Tunables.buffer_source == buffer_source::guard_pages || Align >= 16 ? Align : 16;
    // Each pagemap entry records only one extent start, so extents must be at least an entry long.
    // push_pending_extent() and store_array_extent_size() need arrays over two entries. Shorter ones go to slabs.
    static_assert(Tunables.max_slab_bytes >= 2 * detail::arena::bytes_per_pagemap_entry &&
                  max_alignment <= Tunables.max_slab_bytes);
    // allocate_extent() adds alignment and bytes to an offset below the reservation, in usize.
    static_assert((u64)Tunables.arena_reservation_bytes + max_alignment + Tunables.max_array_extent_bytes
                  <= (usize)-1);
    static constexpr u32 num_size_classes = first_size_class_index(14);
    static constexpr u32 num_pool_pointers =
        num_size_classes + (Tunables.has_pool_per_type ? detail::max_pool_per_type_indexes : 0);
    // reserve_pool_pointers() commits the pages holding the pool pointers of 16-byte aligned array size classes.
    // find_size_class_pool() reads these without testing _committed_pool_pointer_pages.
    static constexpr u32 num_pool_pointers_committed_at_reservation = [] {
        constexpr u32 max_buffer_bytes = detail::max_pool_buffer_bytes(Tunables);
        constexpr u32 bytes = max_buffer_bytes < detail::max_array_size_class_bytes
                              ? max_buffer_bytes : detail::max_array_size_class_bytes;
        constexpr u32 num_pages = (bytes / 16 + pool_pointers_per_page - 1) / pool_pointers_per_page;
        constexpr u32 n = num_pages * pool_pointers_per_page;
        return n < num_pool_pointers ? n : num_pool_pointers;
    }();

    // Returns the size class of size bytes at alignment, a power of two up to max_alignment,
    // or (u32)-1 when size rounded up to a multiple of 16 and of alignment exceeds max_pool_buffer_bytes().
    static constexpr u32 size_class_index(usize size, usize alignment);
    // Returns size_class_index(detail::array_size_class_bytes(bytes, Align), Align).
    // The bytes must be at most detail::max_array_size_class_bytes.
    template<usize Align> static constexpr u32 array_size_class_index(usize bytes);
    // Rounds the size up to a multiple of the alignment, which is at least 16.
    template<usize Size, usize Align> static constexpr detail::pool_constants pool_constants{Size, Align, Tunables};

    constexpr memory_resource() noexcept;
    // Every buffer must be deallocated before destruction.
    ~memory_resource() noexcept;
    fm_DISABLE_MOVE_COPY(memory_resource);

    // Free each buffer with the deallocate() or deallocate_array() matching its allocation and the same arguments,
    // except T when neither T has its own pool. Only buffer_source::slabs accepts others selecting the same pool.
    template<usize Size, usize Align, typename T = void>
    [[fm_always_inline]] [[nodiscard]] void* allocate() noexcept
        requires (std::has_single_bit(Align) && Align <= max_alignment);
    template<usize Size, usize Align, typename T = void>
    [[fm_always_inline]] void deallocate(void* p) noexcept
        requires (std::has_single_bit(Align) && Align <= max_alignment);
    template<usize Align> [[fm_always_inline]] [[nodiscard]] void* allocate_array(usize bytes) noexcept
        requires (std::has_single_bit(Align) && Align <= max_alignment);
    template<usize Align> [[fm_always_inline]] void deallocate_array(void* p, usize bytes) noexcept
        requires (std::has_single_bit(Align) && Align <= max_alignment);
    // Returns the array p resized from old_bytes to bytes. Under buffer_source::slabs, that is p itself when both
    // sizes have the same size class. Otherwise the contents move to a new array and p is freed.
    template<usize Align> [[nodiscard]] void* reallocate_array(void* p, usize old_bytes, usize bytes) noexcept
        requires (std::has_single_bit(Align) && Align <= max_alignment);

    // Gives back empty slabs and decommits free extents except their end pages and the 2 MiB pages they hold in
    // part. Slabs holding buffers cached by other threads, or owned by them, stay.
    void release_unused_memory() noexcept;

    // Each is exact only while no allocate() or deallocate() is running. Buffers in other threads' caches count as
    // allocated.
    template<usize Size, usize Align, typename T = void> u32 num_allocated_buffers() noexcept;
    // Returns the number of allocated buffers in all pools, array extents and large buffers included.
    u32 num_allocated_buffers() noexcept;
    template<usize Size, usize Align, typename T = void> u32 num_committed_slabs() noexcept requires (has_slabs);
    // Returns the number of allocated buffers that no pool counts.
    // Under buffer_source::slabs, only those with a mapping of their own count.
    u32 num_allocated_large_buffers() const noexcept;
    const detail::arena& arena() const noexcept;
    template<usize Size, usize Align, typename T = void>
    const detail::pool_state<Tunables.thread_model>* pool_state() const noexcept;
};

template<typename Tag, tunables Tunables>
constexpr u32 memory_resource<Tag, Tunables>::first_size_class_index(u32 alignment_shift)
{
    u32 ret = 0;
    for (u32 shift = 4; shift < alignment_shift; shift++)
        ret += detail::max_pool_buffer_bytes(Tunables) >> shift;
    return ret;
}

template<typename T, typename Resource>
class allocator
{
    Resource* _resource;

public:
    explicit constexpr allocator(Resource* resource) noexcept;

    [[fm_always_inline]] [[nodiscard]] void* allocate() const noexcept requires (alignof(T) <= Resource::max_alignment);
    [[fm_always_inline]] void deallocate(void* p) const noexcept requires (alignof(T) <= Resource::max_alignment);

    template<typename... Xs>
    [[nodiscard]] T* construct(Xs&&... xs) const noexcept(std::is_nothrow_constructible_v<T, Xs...>)
        requires (alignof(T) <= Resource::max_alignment);
    template<typename... Xs>
    [[nodiscard]] T* construct_with_braces(Xs&&... xs) const
        noexcept(noexcept(::new (std::declval<void*>()) T{std::declval<Xs>()...}))
        requires (alignof(T) <= Resource::max_alignment);
    void destroy(T* p) const noexcept(std::is_nothrow_destructible_v<T>)
        requires (alignof(T) <= Resource::max_alignment);
    template<typename U> void destroy(U*) const = delete;

    // Same constraints as memory_resource's.
    u32 num_allocated_buffers() const noexcept;
    u32 num_committed_slabs() const noexcept requires (Resource::tunables.buffer_source == buffer_source::slabs);
    Resource* resource() const noexcept;
};

template<typename T, typename Resource>
constexpr allocator<T, Resource>::allocator(Resource* resource) noexcept: _resource{resource} {}

} // namespace floormat::slab
