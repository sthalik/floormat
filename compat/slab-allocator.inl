#pragma once
#include "slab-allocator.hpp"
#include "assert.hpp"
#include "assume-aligned.hpp"
#include "atomic.hpp"
#include "construct-at.hpp"
#include "move.hpp"
#include "entity/name-of.hpp"
#include "start-lifetime-as.hpp"
#include "stl/thread.hpp"
#include <bit>
#include <cstring>
#include <new>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif
#if fm_LSAN
#include <sanitizer/lsan_interface.h>
#endif

namespace floormat::slab::detail {

void poison_memory_region(const void* p, usize bytes) noexcept;
void unpoison_memory_region(const void* p, usize bytes) noexcept;

template<thread_model ThreadModel> void push_pool_needing_empty_slab_check(pool_state<ThreadModel>& s) noexcept;
template<thread_model ThreadModel> void set_needs_empty_slab_check(pool_state<ThreadModel>& s) noexcept;

template<thread_model ThreadModel> constexpr u32 num_allocated_buffers(const pool_state<ThreadModel>& s)
{
    if constexpr (ThreadModel == thread_model::single_threaded)
        return s.num_allocations - s.num_deallocations;
    else
        return s.num_allocated_buffers;
}

// Returns the count that allocations add to and frees subtract from in a pool without slabs.
template<thread_model ThreadModel> u32& num_allocated_buffers_without_slabs(pool_state<ThreadModel>& s) noexcept
{
    if constexpr (ThreadModel == thread_model::single_threaded)
        return s.num_allocations;
    else
        return s.num_allocated_buffers;
}

// Returns the slab's bit in nonfull_slab_bitmap, given its first_buffer_offset.
constexpr u32 nonfull_slab_bitmap_index(u32 first_buffer_offset)
{
    constexpr u64 bytes_per_pagemap_entry = arena::bytes_per_pagemap_entry;
    return (u32)(((u64)first_buffer_offset * 16 + bytes_per_pagemap_entry - 1) / bytes_per_pagemap_entry);
}

// Returns whether operator new(bytes) must return a pointer aligned to alignment, a power of two. It owes only
// the alignment of an object of that size, which divides the size, so a 24-byte request owes 8.
constexpr bool is_alignment_guaranteed_without_align_val_t(usize bytes, usize alignment)
{
    return bytes >= alignment && bytes % alignment == 0 && alignment <= __STDCPP_DEFAULT_NEW_ALIGNMENT__;
}

template<u32 NumWords, thread_model ThreadModel>
[[fm_always_inline]] inline char* allocate_buffer(const pool_constants& P, pool_state<ThreadModel>& s,
                                                  u32 buffer_bytes) noexcept
{
    slab_free_bitmap<NumWords>* free_bitmap;
    if constexpr (ThreadModel == thread_model::single_threaded)
    {
        if (!s.free_bitmap_of_lowest_nonfull_slab) [[unlikely]]
            create_nonfull_slab<NumWords>(P, s);
        free_bitmap = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmap_of_lowest_nonfull_slab);
    }
    else
    {
        u32 k = s.lowest_nonfull_slab;
        if (k == (u32)-1) [[unlikely]]
            k = find_or_create_nonfull_slab<NumWords>(P, s);
        free_bitmap = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps) + k;
    }
    auto& f = *free_bitmap;
    u32 w = 0;
    if constexpr (NumWords > 1)
    {
        if constexpr (ThreadModel == thread_model::single_threaded)
            [[assume(f.summary != 0)]];
        w = (u32)std::countr_zero(f.summary);
    }
    const u64 word = f.words[w];
    if constexpr (ThreadModel == thread_model::single_threaded)
        [[assume(word != 0)]];
    const u32 i = w * 64 + (u32)std::countr_zero(word);
    char* first_buffer_address;
    if constexpr (ThreadModel == thread_model::single_threaded)
        first_buffer_address = s.first_buffer_address_of_lowest_nonfull_slab;
    else
        first_buffer_address = s.arena_base + (usize)f.first_buffer_offset * 16;
    char* const p = first_buffer_address + (usize)i * buffer_bytes;
    f.words[w] = word & (word - 1);
    if constexpr (NumWords > 1)
        f.num_allocated_buffers++;
    if constexpr (ThreadModel == thread_model::single_threaded)
        s.num_allocations++;
    else
        s.num_allocated_buffers++;
    if (!f.words[w]) [[unlikely]]
    {
        bool is_slab_used_up = true;
        if constexpr (NumWords > 1)
        {
            f.summary &= f.summary - 1;
            is_slab_used_up = !f.summary;
        }
        if (is_slab_used_up)
            remove_from_nonfull_slab_bitmap(P, s, s.lowest_nonfull_slab_unit);
    }
    return p;
}

// Runs after a deallocation that left slab k without an allocated buffer.
// Not inlined, and called last, so other deallocations save no registers.
template<u32 NumWords>
[[fm_noinline]] void
update_slab_bitmaps_for_emptied_slab(const pool_constants& P, pool_state<thread_model::single_threaded>& s, u32 k,
                                     bool was_slab_full, bool is_empty_slab_given_back) noexcept
{
    if (was_slab_full)
    {
        const auto& f = static_cast<const slab_free_bitmap<NumWords>*>(s.free_bitmaps)[k];
        add_to_nonfull_slab_bitmap(P, s, k, nonfull_slab_bitmap_index(f.first_buffer_offset));
    }
    const bool is_emptied_bit_set = s.emptied_slab_bitmap[0][k / 64] & u64{1} << (k % 64);
    if (is_empty_slab_given_back)
    {
        if (s.kept_empty_slab != k || !is_emptied_bit_set)
            maybe_give_back_empty_slab<NumWords>(P, s, k);
    }
    else if (!is_emptied_bit_set)
        add_to_emptied_slab_bitmap(P, s, k);
}

// Frees p, which lies offset_in_slab bytes into slab k.
template<u32 NumWords, bool IsInSlabOfLastDeallocation>
[[fm_always_inline]] inline void
deallocate_buffer_in_slab(const pool_constants& P, pool_state<thread_model::single_threaded>& s, void* p,
                          u64 offset_in_slab, u32 k, u32 buffer_bytes, u32 buffer_index_multiplier,
                          u32 num_buffers_per_slab, bool is_empty_slab_given_back) noexcept
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[k];
    fm_debug3_assert((char*)p - offset_in_slab == s.arena_base + (usize)f.first_buffer_offset * 16);

    const u32 i = (u32)((offset_in_slab * buffer_index_multiplier) >> 32);
    fm_assert(i * buffer_bytes == offset_in_slab);
    const u32 w = i / 64;
    const u64 mask = u64{1} << (i % 64);

    poison_memory_region(p, buffer_bytes);
    const u64 old = f.words[w];
    fm_assert(!(old & mask));
    f.words[w] = old | mask;
    bool was_slab_full = !old;
    if constexpr (NumWords > 1)
        // The next allocation waits for this store, so a free that doesn't change summary skips it.
        // Testing old in other slabs too costs more, because random frees make that branch unpredictable.
        if (!IsInSlabOfLastDeallocation || !old) [[unlikely]]
        {
            was_slab_full = !f.summary;
            f.summary |= u64{1} << w;
        }
    s.num_deallocations++;
    bool is_slab_empty;
    if constexpr (NumWords > 1)
        is_slab_empty = --f.num_allocated_buffers == 0;
    else
    {
        if (!k)
            num_buffers_per_slab = P.num_buffers_in_first_slab;
        is_slab_empty = f.words[0] == ~u64{0} >> (64 - num_buffers_per_slab);
    }
    if (is_slab_empty) [[unlikely]]
        update_slab_bitmaps_for_emptied_slab<NumWords>(P, s, k, was_slab_full, is_empty_slab_given_back);
    else if (was_slab_full) [[unlikely]]
        add_to_nonfull_slab_bitmap(P, s, k, nonfull_slab_bitmap_index(f.first_buffer_offset));
}

// Frees p without checking whether it lies in the slab cached by the last deallocation.
// With is_slab_cached, p's slab becomes the cached one, unless too many frees in a row missed it.
template<u32 NumWords>
[[fm_always_inline]] inline void deallocate_buffer_outside_slab_of_last_deallocation(
    const pool_constants& P, pool_state<thread_model::single_threaded>& s, void* p, u32 buffer_bytes,
    u32 buffer_index_multiplier, u32 slab_bytes, u32 num_buffers_per_slab, bool is_slab_cached,
    bool is_empty_slab_given_back) noexcept
{
    constexpr u32 bytes_per_pagemap_entry = arena::bytes_per_pagemap_entry;
    constexpr u32 extent_start_mask = (1u << arena::num_extent_start_bits) - 1;

    const usize offset = (usize)((uptr)p - (uptr)s.arena_base);
    fm_debug3_assert(offset < (usize)s.arena->bump_offset * 16);
    // A free at or past a given-back slab's first_buffer_offset of (u32)-1 could pass the checks below.
    fm_assert(offset / 16 < (u32)-1);
    const u32 unit = (u32)(offset / bytes_per_pagemap_entry);
    u32 entry = s.pagemap[unit];
    if ((entry & extent_start_mask) && offset % bytes_per_pagemap_entry >= (entry & extent_start_mask) * 16)
        entry = s.pagemap[unit + 1];
    const u32 k = entry >> arena::num_extent_start_bits;
    fm_assert(k < s.num_slabs_created);
    const u32 first_buffer_offset =
        static_cast<const slab_free_bitmap<NumWords>*>(s.free_bitmaps)[k].first_buffer_offset;
    const u32 bytes = k ? slab_bytes : P.first_slab_bytes;
    // In u64, so a wrong free fails when slab k was given back or lies a multiple of 2^32 bytes away.
    const u64 offset_in_slab = (u64)offset - (u64)first_buffer_offset * 16;
    fm_assert(offset_in_slab < bytes);
    if (is_slab_cached)
    {
        if (s.num_consecutive_slab_misses == max_consecutive_slab_misses ||
            s.num_deallocations != s.num_deallocations_at_last_slab_miss)
            s.num_consecutive_slab_misses = 0;
        s.num_deallocations_at_last_slab_miss = s.num_deallocations + 1;
        const bool is_caching_stopped = ++s.num_consecutive_slab_misses == max_consecutive_slab_misses;
        s.slab_of_last_deallocation = k;
        s.slab_bytes_of_last_deallocation = is_caching_stopped ? 0 : bytes;
        s.first_buffer_address_of_last_deallocation = s.arena_base + (usize)first_buffer_offset * 16;
    }
    deallocate_buffer_in_slab<NumWords, false>(P, s, p, offset_in_slab, k, buffer_bytes, buffer_index_multiplier,
                                               num_buffers_per_slab, is_empty_slab_given_back);
}

// Not inlined, so frees that cache no slab save none of its registers.
template<const pool_constants& P>
[[fm_noinline]] void deallocate_buffer_and_cache_slab(pool_state<thread_model::single_threaded>& s, void* p) noexcept
{
    deallocate_buffer_outside_slab_of_last_deallocation<P.num_bitmap_words_per_slab>(
        P, s, p, P.buffer_bytes, P.buffer_index_multiplier, P.slab_bytes, P.num_buffers_per_slab, true,
        P.is_empty_slab_given_back);
}

// Not inlined, so frees in the cached slab save none of its registers. With P's members read at run time,
// choosing between the first slab's size and the others' is a branch that random frees make unpredictable.
template<const pool_constants& P>
[[fm_noinline]] void deallocate_buffer_outside_slab_of_last_deallocation(pool_state<thread_model::single_threaded>& s,
                                                                         void* p) noexcept
{
    if (P.is_slab_of_last_deallocation_cached && is_slab_caching_active(s)) [[unlikely]]
        deallocate_buffer_and_cache_slab<P>(s, p);
    else
        deallocate_buffer_outside_slab_of_last_deallocation<P.num_bitmap_words_per_slab>(
            P, s, p, P.buffer_bytes, P.buffer_index_multiplier, P.slab_bytes, P.num_buffers_per_slab, false,
            P.is_empty_slab_given_back);
}

template<u32 NumWords>
[[fm_always_inline]] inline void
deallocate_buffer(const pool_constants& P, pool_state<thread_model::single_threaded>& s, void* p, u32 buffer_bytes,
                  u32 buffer_index_multiplier, u32 slab_bytes, u32 num_buffers_per_slab,
                  bool is_slab_of_last_deallocation_cached, bool is_empty_slab_given_back) noexcept
{
    const u64 offset_in_slab_of_last_deallocation =
        (usize)((uptr)p - (uptr)s.first_buffer_address_of_last_deallocation);
    if (is_slab_of_last_deallocation_cached &&
        offset_in_slab_of_last_deallocation < s.slab_bytes_of_last_deallocation)
    {
        deallocate_buffer_in_slab<NumWords, true>(P, s, p, offset_in_slab_of_last_deallocation,
                                                  s.slab_of_last_deallocation, buffer_bytes,
                                                  buffer_index_multiplier, num_buffers_per_slab,
                                                  is_empty_slab_given_back);
    }
    else
        deallocate_buffer_outside_slab_of_last_deallocation<NumWords>(
            P, s, p, buffer_bytes, buffer_index_multiplier, slab_bytes, num_buffers_per_slab,
            is_slab_of_last_deallocation_cached && is_slab_caching_active(s), is_empty_slab_given_back);
}

template<u32 NumWords>
[[fm_noinline]] char* allocate_buffer_in_pool(pool<thread_model::single_threaded>& pool, usize bytes) noexcept
{
    char* const p = allocate_buffer<NumWords>(pool.P, pool.s, pool.P.buffer_bytes);
    unpoison_memory_region(p, bytes);
    return p;
}

template<u32 NumWords, bool IsSlabOfLastDeallocationCached, bool IsEmptySlabGivenBack>
[[fm_noinline]] void deallocate_buffer_in_pool(pool<thread_model::single_threaded>& pool, void* p) noexcept
{
    const pool_constants& P = pool.P;
    if constexpr (IsSlabOfLastDeallocationCached)
        if (has_pagemap_exceeding_l2_cache(*pool.s.arena) && pool.s.num_cached_arrays > 1) [[unlikely]]
            prefetch_and_free_first_cached_arrays<NumWords>(P, pool.s, p);
    deallocate_buffer<NumWords>(P, pool.s, p, P.buffer_bytes, P.buffer_index_multiplier, P.slab_bytes,
                                P.num_buffers_per_slab, IsSlabOfLastDeallocationCached, IsEmptySlabGivenBack);
}

// Returns a buffer of the lowest nonfull slab, marked allocated, or nullptr when allocate_buffer_in_pool() must
// run. The caller passes P.buffer_bytes, so a constant can replace its load.
template<u32 NumWords>
[[fm_always_inline]] inline char* take_buffer_from_lowest_nonfull_slab(pool_state<thread_model::single_threaded>& s,
                                                                       u32 buffer_bytes) noexcept
{
    if (!s.free_bitmap_of_lowest_nonfull_slab) [[unlikely]]
        return nullptr;
    auto& f = *static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmap_of_lowest_nonfull_slab);
    fm_debug3_assert(s.first_buffer_address_of_lowest_nonfull_slab ==
                     s.arena_base + (usize)f.first_buffer_offset * 16);
    u32 w = 0;
    if constexpr (NumWords > 1)
    {
        [[assume(f.summary != 0)]];
        w = (u32)std::countr_zero(f.summary);
    }
    const u64 word = f.words[w];
    [[assume(word != 0)]];
    if (!(word & (word - 1))) [[unlikely]]
    {
        if constexpr (NumWords == 1)
            return nullptr;
        else if (!(f.summary & (f.summary - 1)))
            return nullptr;
        else
            f.summary &= f.summary - 1;
    }
    const u32 i = w * 64 + (u32)std::countr_zero(word);
    char* const p = s.first_buffer_address_of_lowest_nonfull_slab + (usize)i * buffer_bytes;
    f.words[w] = word & (word - 1);
    if constexpr (NumWords > 1)
        f.num_allocated_buffers++;
    s.num_allocations++;
    [[assume(p != nullptr)]];
    return p;
}

// Returns allocate_buffer_in_pool<NumWords>(pool, bytes). Cases needing a call go to that function, so in release
// builds the rest pushes no registers.
template<u32 NumWords, u32 BufferBytes>
char* allocate_buffer_in_pool_fastpath(pool<thread_model::single_threaded>& pool, usize bytes) noexcept
{
    fm_debug3_assert(!BufferBytes || BufferBytes == pool.P.buffer_bytes);
    const u32 buffer_bytes = BufferBytes ? BufferBytes : pool.P.buffer_bytes;
    char* const p = take_buffer_from_lowest_nonfull_slab<NumWords>(pool.s, buffer_bytes);
    if (!p) [[unlikely]]
        [[fm_musttail]] return allocate_buffer_in_pool<NumWords>(pool, bytes);
    else
    {
        unpoison_memory_region(p, bytes);
        return p;
    }
}

// Returns a buffer of the lowest nonfull slab, and caches up to max_buffers_per_refill - 1 more of its buffers.
// The slab's last free buffer stays for allocate_buffer_in_pool(), which then finds the next nonfull slab.
template<u32 NumWords, u32 BufferBytes>
char* refill_cached_buffers(small_array_cache& cache, usize bytes) noexcept
{
    constexpr u32 max_buffers_per_refill = small_array_cache::max_buffers_per_refill;
    pool<thread_model::single_threaded>& pool = *cache.pool;
    pool_state<thread_model::single_threaded>& s = pool.s;
    fm_debug3_assert(!BufferBytes || BufferBytes == pool.P.buffer_bytes);
    fm_debug3_assert(cache.next_freed_array_index % small_array_cache::num_cached_buffer_entries == 0);
    if (!s.free_bitmap_of_lowest_nonfull_slab) [[unlikely]]
        return allocate_buffer_in_pool<NumWords>(pool, bytes);
    const u32 buffer_bytes = BufferBytes ? BufferBytes : pool.P.buffer_bytes;
    auto& f = *static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmap_of_lowest_nonfull_slab);
    char* const first_buffer = s.first_buffer_address_of_lowest_nonfull_slab;
    void** const buffers = cache.cached_buffers;
    // While few of a pool's buffers are allocated, a full refill would cache more than the program needs.
    const u32 max_buffers = num_allocated_buffers(s) < 8 * max_buffers_per_refill ? max_buffers_per_refill / 4
                                                                                 : max_buffers_per_refill;
    const u64 adjacent_buffer_bits = ~u64{0} >> (64 - max_buffers);
    u64 summary = 1;
    if constexpr (NumWords > 1)
        summary = f.summary;
    u32 num_buffers = 0;
    do
    {
        [[assume(summary != 0)]];
        const u32 w = (u32)std::countr_zero(summary);
        const u64 summary_of_later_words = summary & (summary - 1);
        u64 word = f.words[w];
        [[assume(word != 0)]];
        const u32 lowest_bit = (u32)std::countr_zero(word);
        const u64 word_without_adjacent_buffers = word & ~(adjacent_buffer_bits << lowest_bit);
        // Most refills find max_buffers adjacent free buffers, whose addresses need no bit scan each.
        if (!num_buffers && (word >> lowest_bit & adjacent_buffer_bits) == adjacent_buffer_bits &&
            (word_without_adjacent_buffers || summary_of_later_words))
        {
            const u32 highest_index = w * 64 + lowest_bit + max_buffers - 1;
            char* const highest_buffer = first_buffer + (usize)highest_index * buffer_bytes;
            for (u32 i = 0; i < max_buffers; i++)
                buffers[i] = highest_buffer - (usize)i * buffer_bytes;
            num_buffers = max_buffers;
            word = word_without_adjacent_buffers;
        }
        else
        {
            const u32 num_free_buffers = (u32)std::popcount(word) - !summary_of_later_words;
            const u32 num_missing_buffers = max_buffers - num_buffers;
            const u32 end =
                num_buffers + (num_free_buffers < num_missing_buffers ? num_free_buffers : num_missing_buffers);
            for (; num_buffers < end; num_buffers++)
            {
                [[assume(word != 0)]];
                const u32 i = w * 64 + (u32)std::countr_zero(word);
                // The next allocation takes the last cached buffer, so the lowest address goes last.
                buffers[max_buffers - 1 - num_buffers] = first_buffer + (usize)i * buffer_bytes;
                word &= word - 1;
            }
        }
        f.words[w] = word;
        if (word)
            break;
        summary = summary_of_later_words;
    }
    while (num_buffers < max_buffers);
    if (!num_buffers) [[unlikely]]
        return allocate_buffer_in_pool<NumWords>(pool, bytes);
    if constexpr (NumWords > 1)
    {
        f.summary = summary;
        f.num_allocated_buffers += num_buffers;
    }
    s.num_allocations += num_buffers;
    char* const p = static_cast<char*>(buffers[max_buffers - 1]);
    if (num_buffers < max_buffers) [[unlikely]]
        std::memmove(buffers, buffers + max_buffers - num_buffers, (num_buffers - 1) * sizeof *buffers);
    cache.next_freed_array_index += num_buffers - 1;
    unpoison_memory_region(p, bytes);
    [[assume(p != nullptr)]];
    return p;
}

// Frees p, offset_in_slab bytes into slab k, and returns true, or returns false having changed nothing when
// deallocate_buffer() must run. The caller passes P's members of the same names, so constants can replace them.
template<u32 NumWords, bool IsEmptySlabGivenBack>
[[fm_always_inline]] inline bool try_deallocate_buffer_in_slab(
    const pool_constants& P, pool_state<thread_model::single_threaded>& s, void* p, u64 offset_in_slab, u32 k,
    slab_free_bitmap<NumWords>& f, u32 buffer_bytes, u32 buffer_index_multiplier,
    u32 num_buffers_per_slab) noexcept
{
    fm_debug3_assert(&f == static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps) + k);
    fm_debug3_assert((char*)p - offset_in_slab == s.arena_base + (usize)f.first_buffer_offset * 16);
    const u32 i = (u32)((offset_in_slab * buffer_index_multiplier) >> 32);
    fm_assert(i * buffer_bytes == offset_in_slab);
    const u32 w = i / 64;
    const u64 mask = u64{1} << (i % 64);
    const u64 old = f.words[w];
    fm_assert(!(old & mask));
    bool had_free_buffer, is_slab_emptied;
    if constexpr (NumWords > 1)
    {
        had_free_buffer = f.summary != 0;
        is_slab_emptied = f.num_allocated_buffers == 1;
    }
    else
    {
        had_free_buffer = old != 0;
        const u32 num_buffers = k ? num_buffers_per_slab : P.num_buffers_in_first_slab;
        is_slab_emptied = (old | mask) == ~u64{0} >> (64 - num_buffers);
    }
    const bool is_emptied_bit_set = s.emptied_slab_bitmap[0][k / 64] & u64{1} << (k % 64);
    fm_debug3_assert(!IsEmptySlabGivenBack || s.kept_empty_slab != k || is_emptied_bit_set);
    if (!had_free_buffer) [[unlikely]]
        return false;
    // Joined with the test above, this became a select in deallocate_small_array_into_slab(), whose extra
    // register cost a push and a pop on every free.
    if (is_slab_emptied) [[unlikely]]
    {
        if (IsEmptySlabGivenBack ? s.kept_empty_slab != k : !is_emptied_bit_set)
            return false;
    }
    poison_memory_region(p, buffer_bytes);
    f.words[w] = old | mask;
    if constexpr (NumWords > 1)
    {
        f.summary |= u64{1} << w;
        f.num_allocated_buffers--;
    }
    s.num_deallocations++;
    return true;
}

// Frees p and returns true, or returns false having changed nothing when deallocate_buffer_in_pool() must run.
// The caller passes P's members of the same names, so constants can replace their loads.
template<u32 NumWords, bool IsEmptySlabGivenBack>
[[fm_always_inline]] inline bool deallocate_buffer_in_slab_of_last_deallocation(
    const pool_constants& P, pool_state<thread_model::single_threaded>& s, void* p, u32 buffer_bytes,
    u32 buffer_index_multiplier, u32 num_buffers_per_slab) noexcept
{
    const u64 offset_in_slab = (usize)((uptr)p - (uptr)s.first_buffer_address_of_last_deallocation);
    if (offset_in_slab >= s.slab_bytes_of_last_deallocation) [[unlikely]]
        return false;
    const u32 k = s.slab_of_last_deallocation;
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[k];
    return try_deallocate_buffer_in_slab<NumWords, IsEmptySlabGivenBack>(
        P, s, p, offset_in_slab, k, f, buffer_bytes, buffer_index_multiplier, num_buffers_per_slab);
}

// Frees p as deallocate_buffer_in_pool<NumWords, true, IsEmptySlabGivenBack>(pool, p) would, then stores p's slab
// in each of the pool's small array caches.
template<u32 NumWords, bool IsEmptySlabGivenBack>
[[fm_noinline]] void deallocate_small_array_and_cache_slab(pool<thread_model::single_threaded>& pool,
                                                           void* p) noexcept
{
    const pool_constants& P = pool.P;
    pool_state<thread_model::single_threaded>& s = pool.s;
    if (has_pagemap_exceeding_l2_cache(*s.arena)) [[unlikely]]
        prefetch_and_free_first_cached_arrays<NumWords>(P, s, p);
    // The small array caches copy the cached slab, so this free has to cache its own.
    s.num_consecutive_slab_misses = 0;
    deallocate_buffer<NumWords>(P, s, p, P.buffer_bytes, P.buffer_index_multiplier, P.slab_bytes,
                                P.num_buffers_per_slab, true, IsEmptySlabGivenBack);
    const u32 k = s.slab_of_last_deallocation;
    for (u32 i = 0; i < s.num_small_array_caches; i++)
    {
        small_array_cache& cache = s.small_array_caches[i];
        cache.slab_of_last_deallocation = k;
        cache.slab_bytes_of_last_deallocation = s.slab_bytes_of_last_deallocation;
        cache.first_buffer_address_of_last_deallocation = s.first_buffer_address_of_last_deallocation;
        cache.free_bitmap_of_last_deallocation = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps) + k;
    }
}

// Frees p as deallocate_small_array_and_cache_slab<NumWords, IsEmptySlabGivenBack>(*cache.pool, p) would.
// Clang's musttail would need the slow path to take cache, which would then stay in a register until the call.
template<u32 NumWords, bool IsEmptySlabGivenBack, u32 BufferBytes>
void deallocate_small_array_into_slab(small_array_cache& cache, void* p) noexcept
{
    pool<thread_model::single_threaded>& pool = *cache.pool;
    const pool_constants& P = pool.P;
    fm_debug3_assert(!BufferBytes || BufferBytes == P.buffer_bytes);
    const u64 offset_in_slab = (usize)((uptr)p - (uptr)cache.first_buffer_address_of_last_deallocation);
    if (offset_in_slab >= cache.slab_bytes_of_last_deallocation ||
        !try_deallocate_buffer_in_slab<NumWords, IsEmptySlabGivenBack>(
            P, pool.s, p, offset_in_slab, cache.slab_of_last_deallocation,
            *static_cast<slab_free_bitmap<NumWords>*>(cache.free_bitmap_of_last_deallocation),
            BufferBytes ? BufferBytes : P.buffer_bytes,
            BufferBytes ? (u32)buffer_index_multiplier(BufferBytes) : P.buffer_index_multiplier,
            P.num_buffers_per_slab)) [[unlikely]]
        return deallocate_small_array_and_cache_slab<NumWords, IsEmptySlabGivenBack>(pool, p);
}

// Frees p as deallocate_buffer_in_pool<NumWords, true, IsEmptySlabGivenBack> would.
template<u32 NumWords, bool IsEmptySlabGivenBack, u32 BufferBytes>
void deallocate_buffer_in_pool_fastpath(pool<thread_model::single_threaded>& pool, void* p) noexcept
{
    const pool_constants& P = pool.P;
    fm_debug3_assert(!BufferBytes || BufferBytes == P.buffer_bytes);
    if (!deallocate_buffer_in_slab_of_last_deallocation<NumWords, IsEmptySlabGivenBack>(
            P, pool.s, p, BufferBytes ? BufferBytes : P.buffer_bytes,
            BufferBytes ? (u32)buffer_index_multiplier(BufferBytes) : P.buffer_index_multiplier,
            P.num_buffers_per_slab)) [[unlikely]]
        [[fm_musttail]] return deallocate_buffer_in_pool<NumWords, true,
                                                         IsEmptySlabGivenBack>(pool, p);
}

// Returns an array cached by the pool, or nullptr when it caches none.
template<thread_model ThreadModel>
[[fm_always_inline]] inline char* take_cached_array(pool_state<ThreadModel>& s, usize bytes) noexcept
{
    if (!s.num_cached_arrays)
        return nullptr;
    else
    {
        char* const p = static_cast<char*>(s.cached_arrays[--s.num_cached_arrays]);
        unpoison_memory_region(p, bytes);
        [[assume(p != nullptr)]];
        return p;
    }
}

// Caches p and returns true, or returns false when the pool caches max_cached_arrays already.
template<thread_model ThreadModel>
[[fm_always_inline]] inline bool try_cache_array(pool<ThreadModel>& pool, void* p) noexcept
{
    pool_state<ThreadModel>& s = pool.s;
    if (s.num_cached_arrays == s.max_cached_arrays)
        return false;
    else
    {
        poison_memory_region(p, pool.P.buffer_bytes);
        s.cached_arrays[s.num_cached_arrays++] = p;
        return true;
    }
}

template<u32 NumWords>
char* allocate_cached_array_or_buffer_in_pool(pool<thread_model::single_threaded>& pool, usize bytes) noexcept
{
    if (char* const p = take_cached_array(pool.s, bytes))
        return p;
    else
        [[fm_musttail]] return allocate_buffer_in_pool_fastpath<NumWords, 0>(pool, bytes);
}

template<u32 NumWords, bool IsEmptySlabGivenBack>
void cache_array_or_deallocate_buffer_in_pool(pool<thread_model::single_threaded>& pool, void* p) noexcept
{
    if (!try_cache_array(pool, p))
        [[fm_musttail]] return deallocate_buffer_in_pool_fastpath<NumWords, IsEmptySlabGivenBack, 0>(pool, p);
}

template<typename F>
decltype(auto) call_with_num_bitmap_words(u32 num_words, F&& f)
{
    switch (num_words)
    {
    case 1: return f(std::integral_constant<u32, 1>{});
    case 2: return f(std::integral_constant<u32, 2>{});
    case 4: return f(std::integral_constant<u32, 4>{});
    case 8: return f(std::integral_constant<u32, 8>{});
    case 16: return f(std::integral_constant<u32, 16>{});
    case 32: return f(std::integral_constant<u32, 32>{});
    case 64: return f(std::integral_constant<u32, 64>{});
    default: fm_abort("slab::memory_resource: %u bitmap words per slab", num_words);
    }
}

// Calls f with P.num_bitmap_words_per_slab and P.buffer_bytes as integral constants, with 0 for P.buffer_bytes
// unless it is a power of two up to 512. Only those let the fast paths shift instead of multiplying.
template<u64 MaxSlabBytes, typename F>
decltype(auto) call_with_num_bitmap_words_and_buffer_bytes(const pool_constants& P, F&& f)
{
    auto call = [&](auto buffer_bytes) -> decltype(auto) {
        constexpr u32 N = num_bitmap_words_per_slab(num_buffers_per_slab(decltype(buffer_bytes)::value, MaxSlabBytes));
        fm_assert(P.num_bitmap_words_per_slab == N);
        return f(std::integral_constant<u32, N>{}, buffer_bytes);
    };
    switch (P.buffer_bytes)
    {
    case 16: return call(std::integral_constant<u32, 16>{});
    case 32: return call(std::integral_constant<u32, 32>{});
    case 64: return call(std::integral_constant<u32, 64>{});
    case 128: return call(std::integral_constant<u32, 128>{});
    case 256: return call(std::integral_constant<u32, 256>{});
    case 512: return call(std::integral_constant<u32, 512>{});
    default:
        return call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) -> decltype(auto) {
            return f(num_words, std::integral_constant<u32, 0>{});
        });
    }
}

} // namespace floormat::slab::detail

namespace floormat::slab {

template<typename Tag, tunables Tunables>
constexpr memory_resource<Tag, Tunables>::memory_resource() noexcept
{
    _arena.give_back_empty_slabs = &give_back_empty_slabs_of_pools;
    if constexpr (has_thread_cache)
        _arena.give_back_empty_slabs_of_all_pools = &give_back_empty_slabs_of_all_pools;
    else if constexpr (has_array_caches)
    {
        // Cached arrays can keep slabs in use while no pool needs an empty slab check.
        _arena.give_back_empty_slabs_of_all_pools = [](void* resource, bool) noexcept {
            give_back_empty_slabs_of_pools(resource);
        };
        for (u32 i = 0; i < std::size(_small_array_caches); i++)
        {
            detail::small_array_cache& cache = _small_array_caches[i];
            cache.allocate_array_buffer = &create_pool_and_allocate_array_buffer;
            cache.resource = this;
            cache.next_freed_array_index = i * detail::small_array_cache::num_cached_buffer_entries;
            cache.cached_buffers = &_cached_arrays[cache.next_freed_array_index];
        }
    }
    _arena.resource = this;
}

template<typename Tag, tunables Tunables>
constexpr u32 memory_resource<Tag, Tunables>::size_class_index(usize size, usize alignment)
{
    fm_assert((alignment & (alignment - 1)) == 0 && alignment <= max_alignment);
    const usize align = alignment < 16 ? 16 : alignment;
    constexpr usize max_bytes = detail::max_pool_buffer_bytes(Tunables);
    // Rounding up a size near the largest usize would overflow.
    const usize bytes = size > max_bytes ? size : ((size ? size : 1) + align - 1) / align * align;
    if (bytes > max_bytes)
        return (u32)-1;
    else
    {
        u32 shift = 4;
        while ((usize{1} << shift) < align)
            shift++;
        return first_size_class_index(shift) + (u32)(bytes / align) - 1;
    }
}

template<typename Tag, tunables Tunables>
template<usize Align>
constexpr u32 memory_resource<Tag, Tunables>::array_size_class_index(usize bytes)
{
    fm_assert(bytes <= detail::max_array_size_class_bytes);
    if constexpr (Align <= 16)
    {
        const u32 index = detail::array_size_class_indexes[(bytes + 15) / 16];
        [[assume(index < detail::max_array_size_class_bytes / 16)]];
        if constexpr (detail::max_pool_buffer_bytes(Tunables) >= detail::max_array_size_class_bytes)
            return index;
        else
            return index < detail::max_pool_buffer_bytes(Tunables) / 16 ? index : (u32)-1;
    }
    else
        return size_class_index(detail::array_size_class_bytes(bytes, Align), Align);
}

template<typename Tag, tunables Tunables>
memory_resource<Tag, Tunables>::~memory_resource() noexcept
{
    free_pending_extents();
    fm_assert(_arena.num_allocated_array_extents == 0 && _num_allocated_large_buffers == 0);
    for_each_pool([](pool_type* pool) { detail::destroy_pool(pool); });
#if fm_LSAN
    if constexpr (!has_slabs)
        if (_pools != detail::null_pool_pointers<num_pool_pointers_committed_at_reservation>)
            __lsan_unregister_root_region(_pool_pointer_memory.data(), _pool_pointer_memory.size());
#endif
}

template<typename Tag, tunables Tunables>
u64 memory_resource<Tag, Tunables>::load_committed_pool_pointer_pages(u32 word) const noexcept
{
    if constexpr (Tunables.thread_model == thread_model::single_threaded)
        return _committed_pool_pointer_pages[word];
    else
        return atomic_load(&_committed_pool_pointer_pages[word],
                           is_multi_threaded ? memory_order::acquire : memory_order::relaxed);
}

template<typename Tag, tunables Tunables>
auto memory_resource<Tag, Tunables>::find_pool(u32 index) const noexcept -> pool_type*
{
    const u32 page = index / pool_pointers_per_page;
    if (!(load_committed_pool_pointer_pages(page / 64) & u64{1} << (page % 64)))
        return nullptr;
    else if constexpr (is_multi_threaded)
    {
        void** const table = static_cast<void**>(atomic_load(&_pools, memory_order::acquire));
        return static_cast<pool_type*>(atomic_load(table + index, memory_order::acquire));
    }
    else
        return static_cast<pool_type*>(static_cast<void**>(_pools)[index]);
}

template<typename Tag, tunables Tunables>
inline auto memory_resource<Tag, Tunables>::find_array_size_class_pool(usize bytes) const
    noexcept -> pool_type*
{
    fm_debug3_assert(bytes <= num_pool_pointer_copies * 16);
    const u32 i = (u32)((bytes + 15) / 16);
    if constexpr (is_multi_threaded)
        return static_cast<pool_type*>(atomic_load(&_array_size_class_pools[i], memory_order::acquire));
    else
        return static_cast<pool_type*>(_array_size_class_pools[i]);
}

template<typename Tag, tunables Tunables>
inline auto memory_resource<Tag, Tunables>::find_size_class_pool(u32 index) const noexcept
    -> pool_type*
{
    fm_debug3_assert(index < num_pool_pointers_committed_at_reservation);
    if (index < num_pool_pointer_copies)
    {
        if constexpr (is_multi_threaded)
            return static_cast<pool_type*>(atomic_load(&_pool_pointer_copies[index], memory_order::acquire));
        else
            return static_cast<pool_type*>(_pool_pointer_copies[index]);
    }
    else if constexpr (is_multi_threaded)
    {
        void** const table = static_cast<void**>(atomic_load(&_pools, memory_order::acquire));
        return static_cast<pool_type*>(atomic_load(table + index, memory_order::acquire));
    }
    else
        return static_cast<pool_type*>(static_cast<void**>(_pools)[index]);
}

template<typename Tag, tunables Tunables>
template<typename F>
void memory_resource<Tag, Tunables>::for_each_pool(F&& f) const noexcept
{
    for (u32 word = 0; word < std::size(_committed_pool_pointer_pages); word++)
        for (u64 pages = load_committed_pool_pointer_pages(word); pages; pages &= pages - 1)
        {
            const u32 first = (word * 64 + (u32)std::countr_zero(pages)) * pool_pointers_per_page;
            const u32 end = first + pool_pointers_per_page < num_pool_pointers ? first + pool_pointers_per_page
                                                                               : num_pool_pointers;
            for (u32 i = first; i < end; i++)
                if (pool_type* const pool = find_pool(i))
                    f(pool);
        }
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
auto memory_resource<Tag, Tunables>::find_pool() const noexcept -> pool_type*
{
    if constexpr (has_own_pool<T>)
    {
        const u32 i = atomic_load(&detail::pool_per_type_index<T>, memory_order::relaxed);
        if (i == (u32)-1)
            return nullptr;
        else
            return find_pool(num_size_classes + i);
    }
    else
    {
        constexpr u32 index = size_class_index(Size, Align);
        if constexpr (index < num_pool_pointers_committed_at_reservation)
            return find_size_class_pool(index);
        else
            return find_pool(index);
    }
}

template<typename Tag, tunables Tunables>
void memory_resource<Tag, Tunables>::give_back_empty_slabs_of_pools(void* resource) noexcept
{
    auto& r = *static_cast<memory_resource*>(resource);
    if constexpr (has_array_caches)
    {
        for (const detail::small_array_cache& cache : r._small_array_caches)
            if (cache.next_freed_array_index % detail::small_array_cache::num_cached_buffer_entries)
            {
                // Null if an array was freed with the wrong size, and this size has no pool yet.
                fm_assert(cache.deallocate_array_buffer);
                detail::free_cached_arrays(*cache.pool);
            }
        for (usize bytes = num_pool_pointer_copies * 16 + 1; bytes <= detail::max_bytes_per_cached_array; )
        {
            const u32 index = array_size_class_index<16>(bytes);
            pool_type* const pool = r.find_size_class_pool(index);
            if (pool && pool->s.num_cached_arrays)
                detail::free_cached_arrays(*pool);
            bytes = ((usize)index + 1) * 16 + 1;
        }
    }
    u32 i = atomic_exchange(&r._arena.first_pool_needing_empty_slab_check, (u32)-1, memory_order::acquire);
    while (i != (u32)-1)
    {
        pool_type* const pool = r.find_pool(i);
        auto& s = pool->s;
        i = s.next_pool_needing_empty_slab_check;
        if constexpr (is_multi_threaded)
        {
            if (!detail::try_lock_pool(s))
                detail::push_pool_needing_empty_slab_check(s);
            else
            {
                detail::give_back_empty_slabs(pool->P, s);
                s.needs_empty_slab_check = 0;
                detail::unlock_pool(s);
            }
        }
        else
        {
            detail::give_back_empty_slabs(pool->P, s);
            s.needs_empty_slab_check = 0;
        }
    }
}

template<typename Tag, tunables Tunables>
void memory_resource<Tag, Tunables>::give_back_empty_slabs_of_all_pools(void* resource,
                                                                        bool should_wait_for_held_locks) noexcept
{
    static_cast<memory_resource*>(resource)->for_each_pool([should_wait_for_held_locks](pool_type* pool) {
        // While a thread creates a slab to refill its bin of a pool, it caches no buffer and owns no slab of it.
        // Freeing into thread-owned slabs takes pool locks itself, so it runs before this pool's lock is taken.
        if constexpr (has_thread_cache)
            free_cached_buffers_of_calling_thread(*pool);
        if (should_wait_for_held_locks)
            detail::lock_pool(pool->s);
        if (should_wait_for_held_locks || detail::try_lock_pool(pool->s))
        {
            // A pool that never created a slab may not have its emptied slab bitmap committed.
            if (pool->s.needs_empty_slab_check)
                detail::give_back_empty_slabs(pool->P, pool->s);
            detail::unlock_pool(pool->s);
        }
    });
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
auto memory_resource<Tag, Tunables>::find_or_create_pool() noexcept -> pool_type*
{
    if constexpr (has_own_pool<T>)
    {
        const u32 i = detail::find_or_assign_pool_per_type_index(detail::pool_per_type_index<T>, name_of<T>);
        return find_or_create_pool(num_size_classes + i, Size, Align);
    }
    else
        return find_or_create_pool(size_class_index(Size, Align), Size, Align);
}

template<typename Tag, tunables Tunables>
void** memory_resource<Tag, Tunables>::reserve_pool_pointers() noexcept
{
    if (_pools == detail::null_pool_pointers<num_pool_pointers_committed_at_reservation>)
    {
        _pool_pointer_memory.reserve(num_pool_pointers * sizeof(void*));
#if fm_LSAN
        // LeakSanitizer doesn't scan mmap'd memory, and without slabs only this mapping points to some pools.
        if constexpr (!has_slabs)
            __lsan_register_root_region(_pool_pointer_memory.data(), _pool_pointer_memory.size());
#endif
        commit_pool_pointer_pages(0, (num_pool_pointers_committed_at_reservation + pool_pointers_per_page - 1) /
                                     pool_pointers_per_page);
        if constexpr (is_multi_threaded)
            atomic_store(&_pools, _pool_pointer_memory.data(), memory_order::release);
        else
            _pools = _pool_pointer_memory.data();
    }
    return static_cast<void**>(_pools);
}

template<typename Tag, tunables Tunables>
void memory_resource<Tag, Tunables>::commit_pool_pointer_pages(u32 first_page, u32 end_page) noexcept
{
    const u32 first = first_page * pool_pointers_per_page;
    const u32 end = end_page * pool_pointers_per_page < num_pool_pointers ? end_page * pool_pointers_per_page
                                                                          : num_pool_pointers;
    _pool_pointer_memory.commit((usize)first * sizeof(void*), (usize)(end - first) * sizeof(void*));
    start_lifetime_as_array<void*>(reinterpret_cast<void**>(_pool_pointer_memory.data()) + first, end - first);
    for (u32 page = first_page; page < end_page; page++)
    {
        u64& committed = _committed_pool_pointer_pages[page / 64];
        if constexpr (Tunables.thread_model == thread_model::single_threaded)
            committed |= u64{1} << (page % 64);
        else
            atomic_store(&committed, committed | u64{1} << (page % 64), memory_order::release);
    }
}

template<typename Tag, tunables Tunables>
template<u32 NumWords, u32 BufferBytes>
constexpr auto memory_resource<Tag, Tunables>::allocate_array_buffer_function()
{
    if constexpr (has_thread_cache)
        return &allocate_buffer_with_thread_cache;
    else
        return &detail::allocate_buffer_in_pool_fastpath<NumWords, BufferBytes>;
}

template<typename Tag, tunables Tunables>
template<u32 NumWords, u32 BufferBytes>
constexpr auto memory_resource<Tag, Tunables>::deallocate_array_buffer_function()
{
    constexpr bool is_empty_slab_given_back = Tunables.is_empty_slab_given_back;
    if constexpr (has_thread_cache)
        return &deallocate_buffer_with_thread_cache;
    else if constexpr (Tunables.is_slab_of_last_deallocation_cached)
        return &detail::deallocate_buffer_in_pool_fastpath<NumWords, is_empty_slab_given_back, BufferBytes>;
    else
        return &detail::deallocate_buffer_in_pool<NumWords, false, is_empty_slab_given_back>;
}

template<typename Tag, tunables Tunables>
auto memory_resource<Tag, Tunables>::find_or_create_pool(u32 index, usize bytes, usize alignment) noexcept
    -> pool_type*
{
    const detail::pool_constants P{bytes, alignment, Tunables};
    if constexpr (is_multi_threaded)
    {
        for (u32 expected = 0;
             !atomic_compare_exchange(&_is_pool_creation_in_progress, expected, 1u, memory_order::acquire);
             expected = 0)
            while (atomic_load(&_is_pool_creation_in_progress, memory_order::relaxed))
                std::this_thread::yield();
    }
    void** const table = reserve_pool_pointers();
    if (const u32 page = index / pool_pointers_per_page;
        !(_committed_pool_pointer_pages[page / 64] & u64{1} << (page % 64)))
        commit_pool_pointer_pages(page, page + 1);
    auto* pool = static_cast<pool_type*>(table[index]);
    if (!pool)
    {
        if constexpr (!has_slabs)
            pool = detail::create_pool<Tunables.thread_model>(P, nullptr);
        else
        {
            detail::reserve_arena_addr_range(_arena);
            pool = detail::create_pool<Tunables.thread_model>(P, &_arena);
            pool->s.pool_pointer_index = index;
            detail::call_with_num_bitmap_words_and_buffer_bytes<Tunables.max_slab_bytes>(
                P, [&](auto num_words, auto buffer_bytes) {
                    constexpr u32 N = decltype(num_words)::value, B = decltype(buffer_bytes)::value;
                    pool->allocate_array_buffer = allocate_array_buffer_function<N, B>();
                    pool->deallocate_array_buffer = deallocate_array_buffer_function<N, B>();
                    if constexpr (has_array_caches)
                    {
                        for (u32 i = 0; i < std::size(_small_array_caches); i++)
                        {
                            if (detail::array_size_class_indexes[i] != index)
                                continue;
                            detail::small_array_cache& cache = _small_array_caches[i];
                            cache.allocate_array_buffer = &detail::refill_cached_buffers<N, B>;
                            cache.deallocate_array_buffer = &detail::deallocate_small_array_into_slab<
                                N, Tunables.is_empty_slab_given_back, B>;
                            cache.pool = pool;
                            if (!pool->s.num_small_array_caches++)
                                pool->s.small_array_caches = &cache;
                        }
                        if constexpr (B == 0)
                            if (index >= num_pool_pointer_copies && index < first_size_class_index(5) &&
                                P.buffer_bytes <= detail::max_bytes_per_cached_array)
                            {
                                pool->allocate_array_buffer = &detail::allocate_cached_array_or_buffer_in_pool<N>;
                                pool->deallocate_array_buffer = &detail::cache_array_or_deallocate_buffer_in_pool<
                                    N, Tunables.is_empty_slab_given_back>;
                                pool->s.max_cached_arrays = detail::num_cacheable_arrays(P.buffer_bytes);
                            }
                    }
                });
        }
        if constexpr (is_multi_threaded)
            atomic_store(&table[index], pool, memory_order::release);
        else
            table[index] = pool;
        if (index < num_pool_pointer_copies)
        {
            if constexpr (is_multi_threaded)
                atomic_store(&_pool_pointer_copies[index], pool, memory_order::release);
            else
                _pool_pointer_copies[index] = pool;
            for (u32 i = 0; i < std::size(_array_size_class_pools); i++)
            {
                if (detail::array_size_class_indexes[i] != index)
                    continue;
                if constexpr (is_multi_threaded)
                    atomic_store(&_array_size_class_pools[i], pool, memory_order::release);
                else
                    _array_size_class_pools[i] = pool;
            }
        }
    }
    if constexpr (is_multi_threaded)
        atomic_store(&_is_pool_creation_in_progress, 0u, memory_order::release);
    return pool;
}

template<typename Tag, tunables Tunables>
void* memory_resource<Tag, Tunables>::allocate_without_slabs(pool_type* pool, usize bytes,
                                                             usize alignment) noexcept
{
    if constexpr (Tunables.buffer_source == buffer_source::guard_pages)
        return _guard_page_resource.allocate(bytes, alignment, pool);
    else
    {
        void* const p = detail::is_alignment_guaranteed_without_align_val_t(bytes, alignment)
                        ? ::operator new(bytes, std::nothrow)
                        : ::operator new(bytes, std::align_val_t{alignment}, std::nothrow);
        if (!p) [[unlikely]]
            fm_abort("slab::memory_resource: operator new of %zu bytes at alignment %zu failed", bytes, alignment);
        mark_buffer_allocated(p, pool, bytes, alignment);
        return p;
    }
}

template<typename Tag, tunables Tunables>
void memory_resource<Tag, Tunables>::deallocate_without_slabs(pool_type* pool, void* p, usize bytes,
                                                              usize alignment) noexcept
{
    if constexpr (Tunables.buffer_source == buffer_source::guard_pages)
        _guard_page_resource.deallocate(p, bytes, alignment, pool);
    else
    {
        mark_buffer_freed(p, pool, bytes, alignment);
#ifdef __cpp_sized_deallocation
        if (detail::is_alignment_guaranteed_without_align_val_t(bytes, alignment))
            ::operator delete(p, bytes);
        else
            ::operator delete(p, bytes, std::align_val_t{alignment});
#else
        if (detail::is_alignment_guaranteed_without_align_val_t(bytes, alignment))
            ::operator delete(p);
        else
            ::operator delete(p, std::align_val_t{alignment});
#endif
    }
}

template<typename Tag, tunables Tunables>
inline detail::thread_cache_bin*
memory_resource<Tag, Tunables>::find_thread_cache_bin(pool_type& pool) noexcept
{
    const detail::thread_cache& cache = detail::current_thread_cache;
    const u32 key = pool.s.thread_cache_key;
    detail::thread_cache_bin* bin = nullptr;
    if (key < cache.num_bins) [[likely]]
        bin = cache.bins[key];
    fm_debug3_assert(!bin || bin->pool == &pool);
    return bin;
}

template<typename Tag, tunables Tunables>
inline char*
memory_resource<Tag, Tunables>::allocate_buffer_with_thread_cache(pool_type& pool, usize bytes) noexcept
{
    detail::thread_cache_bin* const bin = find_thread_cache_bin(pool);
    char* p;
    if (bin && bin->num_buffers) [[likely]]
        p = static_cast<char*>(bin->buffers[--bin->num_buffers]);
    else
        p = detail::refill_thread_cache_bin(pool, bin);
    detail::unpoison_memory_region(p, bytes);
    return p;
}

template<typename Tag, tunables Tunables>
inline void
memory_resource<Tag, Tunables>::deallocate_buffer_with_thread_cache(pool_type& pool, void* p) noexcept
{
    detail::thread_cache_bin* const bin = find_thread_cache_bin(pool);
    if (bin && bin->num_buffers < bin->capacity) [[likely]]
    {
        detail::poison_memory_region(p, pool.P.buffer_bytes);
        bin->buffers[bin->num_buffers++] = p;
    }
    else
        detail::push_to_thread_cache_bin_slowpath(pool, p, bin);
}

template<typename Tag, tunables Tunables>
inline void memory_resource<Tag, Tunables>::free_cached_buffers_of_calling_thread(pool_type& pool) noexcept
{
    if (detail::thread_cache_bin* const bin = find_thread_cache_bin(pool))
    {
        detail::free_buffers_of_thread_cache_bin(pool, *bin);
        detail::return_empty_owned_slabs_to_pool(pool, *bin);
    }
}

template<typename Tag, tunables Tunables>
inline char*
memory_resource<Tag, Tunables>::allocate_small_array(detail::small_array_cache& cache, usize bytes) noexcept
{
    if (cache.next_freed_array_index % detail::small_array_cache::num_cached_buffer_entries == 0) [[likely]]
    {
        char* const p = cache.allocate_array_buffer(cache, bytes);
        [[assume(p != nullptr)]];
        return p;
    }
    else
    {
        char* const p = static_cast<char*>(_cached_arrays[--cache.next_freed_array_index]);
        detail::unpoison_memory_region(p, bytes);
        [[assume(p != nullptr)]];
        return p;
    }
}

template<typename Tag, tunables Tunables>
char* memory_resource<Tag, Tunables>::create_pool_and_allocate_array_buffer(detail::small_array_cache& cache,
                                                                            usize bytes) noexcept
{
    return static_cast<char*>(
        static_cast<memory_resource*>(cache.resource)->template allocate_array_slowpath<16>(bytes));
}

template<typename Tag, tunables Tunables>
inline void
memory_resource<Tag, Tunables>::deallocate_small_array(detail::small_array_cache& cache, void* p) noexcept
{
    fm_debug3_assert(cache.deallocate_array_buffer);
    const u32 i = cache.next_freed_array_index;
    if ((i + 1) % detail::small_array_cache::num_cached_buffer_entries == 0) [[likely]]
        cache.deallocate_array_buffer(cache, p);
    else
    {
        detail::poison_memory_region(p, cache.pool->P.buffer_bytes);
        cache.next_freed_array_index = i + 1;
        _cached_arrays[i] = p;
    }
}

template<typename Tag, tunables Tunables>
auto memory_resource<Tag, Tunables>::check_thread_collision() noexcept
{
#ifdef FM_NO_DEBUG3
    return detail::no_thread_collision_check{};
#else
    if constexpr (Tunables.thread_model == thread_model::single_threaded)
        return detail::thread_collision_check{_calling_thread_id};
    else
        return detail::no_thread_collision_check{};
#endif
}

#ifndef FM_NO_DEBUG3
template<typename Tag, tunables Tunables>
detail::allocation_record
memory_resource<Tag, Tunables>::make_allocation_record(pool_type* pool, usize bytes, usize alignment) noexcept
{
    if (has_slabs && pool)
        return {.owner = pool, .bytes = 0, .alignment_shift = 0};
    else
        return {.owner = pool ? static_cast<void*>(pool) : this, .bytes = bytes,
                .alignment_shift = (u64)std::countr_zero(alignment)};
}

template<typename Tag, tunables Tunables>
template<usize Align>
auto memory_resource<Tag, Tunables>::find_array_pool(usize bytes) const noexcept -> pool_type*
{
    const u32 index = bytes <= detail::max_array_size_class_bytes ? array_size_class_index<Align>(bytes) : (u32)-1;
    return index != (u32)-1 ? find_pool(index) : nullptr;
}
#endif

template<typename Tag, tunables Tunables>
inline void memory_resource<Tag, Tunables>::mark_buffer_allocated(
    [[maybe_unused]] const void* p, [[maybe_unused]] pool_type* pool, [[maybe_unused]] usize bytes,
    [[maybe_unused]] usize alignment) noexcept
{
#ifndef FM_NO_DEBUG3
    detail::add_allocation_record(p, make_allocation_record(pool, bytes, alignment));
#endif
}

template<typename Tag, tunables Tunables>
template<usize Align>
inline void memory_resource<Tag, Tunables>::mark_array_allocated([[maybe_unused]] const void* p,
                                                                 [[maybe_unused]] usize bytes) noexcept
{
#ifndef FM_NO_DEBUG3
    mark_buffer_allocated(p, find_array_pool<Align>(bytes), bytes, min_buffer_alignment<Align>);
#endif
}

template<typename Tag, tunables Tunables>
inline void memory_resource<Tag, Tunables>::mark_buffer_freed(
    [[maybe_unused]] const void* p, [[maybe_unused]] pool_type* pool, [[maybe_unused]] usize bytes,
    [[maybe_unused]] usize alignment) noexcept
{
#ifndef FM_NO_DEBUG3
    detail::remove_allocation_record(p, make_allocation_record(pool, bytes, alignment));
#endif
}

template<typename Tag, tunables Tunables>
template<usize Align>
inline void memory_resource<Tag, Tunables>::mark_array_freed([[maybe_unused]] const void* p,
                                                             [[maybe_unused]] usize bytes) noexcept
{
#ifndef FM_NO_DEBUG3
    if constexpr (has_slabs)
        mark_buffer_freed(p, find_array_pool<Align>(bytes), bytes, min_buffer_alignment<Align>);
#endif
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
inline void memory_resource<Tag, Tunables>::check_object_allocated([[maybe_unused]] const void* p) noexcept
{
#ifndef FM_NO_DEBUG3
    if constexpr (Tunables.buffer_source != buffer_source::guard_pages)
    {
        pool_type* pool;
        if constexpr (size_class_index(Size, Align) == (u32)-1)
            pool = find_array_pool<Align>(Size);
        else if constexpr (has_own_pool<T>)
            pool = find_pool<Size, Align, T>();
        else
            pool = find_pool<Size, Align, void>();
        detail::check_allocation_record(p, make_allocation_record(pool, Size, min_buffer_alignment<Align>));
    }
#endif
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
inline void* memory_resource<Tag, Tunables>::allocate() noexcept
    requires (std::has_single_bit(Align) && Align <= max_alignment)
{
    if constexpr (!std::is_void_v<T>)
        static_assert(Size == sizeof(T) && Align == alignof(T));
    const auto _ = check_thread_collision();
    constexpr u32 index = size_class_index(Size, Align);
    if constexpr (!std::is_void_v<T> && !has_own_pool<T>)
        return allocate<Size, Align, void>();
    else if constexpr (index == (u32)-1)
        return assume_aligned<min_buffer_alignment<Align>>(allocate_array<Align>(Size));
    else
    {
        constexpr auto& P = pool_constants<Size, Align>;
        pool_type* pool = find_pool<Size, Align, T>();
        if (!pool) [[unlikely]]
            pool = find_or_create_pool<Size, Align, T>();
        if constexpr (!has_slabs)
        {
            void* const p = allocate_without_slabs(pool, Size, min_buffer_alignment<Align>);
            atomic_fetch_add(&detail::num_allocated_buffers_without_slabs(pool->s), 1u, memory_order::relaxed);
            return assume_aligned<min_buffer_alignment<Align>>(p);
        }
        else if constexpr (has_thread_cache)
        {
            char* const p = allocate_buffer_with_thread_cache(*pool, Size);
            mark_buffer_allocated(p, pool, Size, P.buffer_align);
            return assume_aligned<P.buffer_align>(p);
        }
        else
        {
            char* const p = detail::allocate_buffer<P.num_bitmap_words_per_slab>(P, pool->s, P.buffer_bytes);
            detail::unpoison_memory_region(p, Size);
            mark_buffer_allocated(p, pool, Size, P.buffer_align);
            return assume_aligned<P.buffer_align>(p);
        }
    }
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
inline void memory_resource<Tag, Tunables>::deallocate(void* p) noexcept
    requires (std::has_single_bit(Align) && Align <= max_alignment)
{
    if constexpr (!std::is_void_v<T>)
        static_assert(Size == sizeof(T) && Align == alignof(T));
    const auto _ = check_thread_collision();
    constexpr u32 index = size_class_index(Size, Align);
    if constexpr (!std::is_void_v<T> && !has_own_pool<T>)
        deallocate<Size, Align, void>(p);
    else if constexpr (index == (u32)-1)
        deallocate_array<Align>(p, Size);
    else
    {
        constexpr auto& P = pool_constants<Size, Align>;
        pool_type* const pool = find_pool<Size, Align, T>();
        fm_debug3_assert(pool);
        if constexpr (has_slabs)
            mark_buffer_freed(p, pool, Size, P.buffer_align);
        if constexpr (!has_slabs)
        {
            deallocate_without_slabs(pool, p, Size, min_buffer_alignment<Align>);
            atomic_fetch_sub(&detail::num_allocated_buffers_without_slabs(pool->s), 1u, memory_order::relaxed);
        }
        else if constexpr (has_thread_cache)
            deallocate_buffer_with_thread_cache(*pool, p);
        else
        {
            auto& s = pool->s;
            const u64 offset_in_slab = (usize)((uptr)p - (uptr)s.first_buffer_address_of_last_deallocation);
            if (P.is_slab_of_last_deallocation_cached && offset_in_slab < s.slab_bytes_of_last_deallocation)
                detail::deallocate_buffer_in_slab<P.num_bitmap_words_per_slab, true>(
                    P, s, p, offset_in_slab, s.slab_of_last_deallocation, P.buffer_bytes, P.buffer_index_multiplier,
                    P.num_buffers_per_slab, P.is_empty_slab_given_back);
            else
                detail::deallocate_buffer_outside_slab_of_last_deallocation<P>(s, p);
        }
    }
}

// With a constant bytes, the size class and the functions its pool calls are known at compile time.
template<typename Tag, tunables Tunables>
template<usize Align>
inline void* memory_resource<Tag, Tunables>::allocate_array(usize bytes) noexcept
    requires (std::has_single_bit(Align) && Align <= max_alignment)
{
    if constexpr (!has_slabs)
        return allocate_array_fastpath<Align>(bytes);
    else if (!__builtin_constant_p(bytes) || bytes > detail::max_array_size_class_bytes ||
             array_size_class_index<Align>(bytes) == (u32)-1)
    {
        void* const p = allocate_array_fastpath<Align>(bytes);
        mark_array_allocated<Align>(p, bytes);
        return p;
    }
    else
    {
        const auto _ = check_thread_collision();
        if constexpr (has_array_caches && Align <= 16)
            if (bytes <= num_pool_pointer_copies * 16)
            {
                void* const p = allocate_small_array(_small_array_caches[(bytes + 15) / 16], bytes);
                mark_array_allocated<Align>(p, bytes);
                return assume_aligned<16>(p);
            }
        const u32 index = array_size_class_index<Align>(bytes);
        pool_type* const pool = Align <= 16 ? find_size_class_pool(index) : find_pool(index);
        if (!pool) [[unlikely]]
        {
            void* const p = allocate_array_slowpath<Align>(bytes);
            mark_array_allocated<Align>(p, bytes);
            return p;
        }
        else
        {
            const u32 buffer_bytes =
                Align <= 16 ? (index + 1) * 16 : (u32)detail::array_size_class_bytes(bytes, Align);
            fm_debug3_assert(buffer_bytes == pool->P.buffer_bytes);
            if constexpr (has_array_caches && Align <= 16)
                if (buffer_bytes <= detail::max_bytes_per_cached_array)
                    if (void* const p = detail::take_cached_array(pool->s, bytes))
                    {
                        mark_buffer_allocated(p, pool, bytes, Align);
                        return assume_aligned<16>(p);
                    }
            const u32 num_words = detail::num_bitmap_words_per_slab(
                detail::num_buffers_per_slab(buffer_bytes, Tunables));
            void* const buffer = detail::call_with_num_bitmap_words(num_words, [=](auto n) {
                constexpr u32 N = decltype(n)::value;
                char* p;
                if constexpr (Tunables.thread_model == thread_model::single_threaded)
                {
                    p = detail::take_buffer_from_lowest_nonfull_slab<N>(pool->s, buffer_bytes);
                    if (!p) [[unlikely]]
                        p = detail::allocate_buffer_in_pool<N>(*pool, bytes);
                    else
                        detail::unpoison_memory_region(p, bytes);
                }
                else
                    p = allocate_array_buffer_function<N>()(*pool, bytes);
                return assume_aligned<(Align < 16 ? 16 : Align)>(p);
            });
            mark_buffer_allocated(buffer, pool, bytes, Align);
            return buffer;
        }
    }
}

template<typename Tag, tunables Tunables>
template<usize Align>
void* memory_resource<Tag, Tunables>::allocate_array_fastpath(usize bytes) noexcept
{
    if constexpr (has_slabs)
    {
        const auto _ = check_thread_collision();
        if (Align <= 16 && bytes <= num_pool_pointer_copies * 16) [[likely]]
        {
            if constexpr (has_array_caches)
                return assume_aligned<16>(allocate_small_array(_small_array_caches[(bytes + 15) / 16], bytes));
            else
            {
                pool_type* const pool = find_array_size_class_pool(bytes);
                if (pool) [[likely]]
                    return assume_aligned<(Align < 16 ? 16 : Align)>(pool->allocate_array_buffer(*pool, bytes));
            }
        }
        else if (bytes <= detail::max_array_size_class_bytes) [[likely]]
        {
            const u32 index = array_size_class_index<Align>(bytes);
            if (index != (u32)-1) [[likely]]
            {
                [[assume(Align > 16 || index >= num_pool_pointer_copies)]];
                pool_type* const pool = Align <= 16 ? find_size_class_pool(index) : find_pool(index);
                if (pool) [[likely]]
                    return assume_aligned<(Align < 16 ? 16 : Align)>(pool->allocate_array_buffer(*pool, bytes));
            }
        }
    }
    return allocate_array_slowpath<Align>(bytes);
}

template<typename Tag, tunables Tunables>
template<usize Align>
void* memory_resource<Tag, Tunables>::allocate_array_slowpath(usize bytes) noexcept
{
    constexpr usize align = Align < 16 ? 16 : Align;
    const auto _ = check_thread_collision();
    const u32 index = bytes <= detail::max_array_size_class_bytes ? array_size_class_index<Align>(bytes) : (u32)-1;
    if (index != (u32)-1)
    {
        pool_type* pool = find_pool(index);
        if (!pool) [[unlikely]]
            pool = find_or_create_pool(index, Align <= 16 ? ((usize)index + 1) * 16
                                                          : detail::array_size_class_bytes(bytes, Align), Align);
        if constexpr (!has_slabs)
        {
            void* const p = allocate_without_slabs(pool, bytes, min_buffer_alignment<Align>);
            atomic_fetch_add(&detail::num_allocated_buffers_without_slabs(pool->s), 1u, memory_order::relaxed);
            return assume_aligned<min_buffer_alignment<Align>>(p);
        }
        else
            return assume_aligned<align>(pool->allocate_array_buffer(*pool, bytes));
    }
    else if constexpr (!has_slabs)
    {
        if constexpr (Tunables.thread_model == thread_model::single_threaded)
            _num_allocated_large_buffers++;
        else
            atomic_fetch_add(&_num_allocated_large_buffers, 1u, memory_order::relaxed);
        return assume_aligned<min_buffer_alignment<Align>>(
            allocate_without_slabs(nullptr, bytes, min_buffer_alignment<Align>));
    }
    else if (bytes > Tunables.max_array_extent_bytes / 16 * 16)
    {
        if constexpr (Tunables.thread_model == thread_model::single_threaded)
            _num_allocated_large_buffers++;
        else
            atomic_fetch_add(&_num_allocated_large_buffers, 1u, memory_order::relaxed);
        return assume_aligned<Align>(detail::allocate_large_buffer(bytes, Align));
    }
    else
    {
        const u32 extent_bytes = (u32)(bytes + 15) / 16 * 16;
        const u32 first = detail::allocate_extent<Tunables.thread_model, Tunables.decommit_policy>(
            _arena, extent_bytes, (u32)align, detail::arena::array_extent_marker, (u32)bytes);
        char* const p = _arena.base + (usize)first * 16;
        detail::poison_memory_region(p, extent_bytes);
        detail::unpoison_memory_region(p, bytes);
        return assume_aligned<align>(p);
    }
}

template<typename Tag, tunables Tunables>
template<usize Align>
inline void memory_resource<Tag, Tunables>::deallocate_array(void* p, usize bytes) noexcept
    requires (std::has_single_bit(Align) && Align <= max_alignment)
{
    mark_array_freed<Align>(p, bytes);
    if constexpr (!has_slabs)
        deallocate_array_fastpath<Align>(p, bytes);
    else if (!__builtin_constant_p(bytes) || bytes > detail::max_array_size_class_bytes ||
             array_size_class_index<Align>(bytes) == (u32)-1)
        deallocate_array_fastpath<Align>(p, bytes);
    else
    {
        const auto _ = check_thread_collision();
        if constexpr (has_array_caches && Align <= 16)
            if (bytes <= num_pool_pointer_copies * 16)
                return deallocate_small_array(_small_array_caches[(bytes + 15) / 16], p);
        const u32 index = array_size_class_index<Align>(bytes);
        pool_type* const pool = Align <= 16 ? find_size_class_pool(index) : find_pool(index);
        fm_debug3_assert(pool);
        const u32 buffer_bytes = Align <= 16 ? (index + 1) * 16 : (u32)detail::array_size_class_bytes(bytes, Align);
        fm_debug3_assert(buffer_bytes == pool->P.buffer_bytes);
        if constexpr (has_array_caches && Align <= 16)
            if (buffer_bytes <= detail::max_bytes_per_cached_array && detail::try_cache_array(*pool, p))
                return;
        const u32 num_buffers_per_slab = (u32)detail::num_buffers_per_slab(buffer_bytes, Tunables);
        const u32 num_words = detail::num_bitmap_words_per_slab(num_buffers_per_slab);
        detail::call_with_num_bitmap_words(num_words, [=](auto n) {
            constexpr u32 N = decltype(n)::value;
            constexpr bool is_empty_slab_given_back = Tunables.is_empty_slab_given_back;
            if constexpr (Tunables.thread_model == thread_model::single_threaded &&
                          Tunables.is_slab_of_last_deallocation_cached)
            {
                if (!detail::deallocate_buffer_in_slab_of_last_deallocation<N, is_empty_slab_given_back>(
                        pool->P, pool->s, p, buffer_bytes, (u32)detail::buffer_index_multiplier(buffer_bytes),
                        num_buffers_per_slab)) [[unlikely]]
                    detail::deallocate_buffer_in_pool<N, true,
                                                      is_empty_slab_given_back>(*pool, p);
            }
            else
                deallocate_array_buffer_function<N>()(*pool, p);
        });
    }
}

template<typename Tag, tunables Tunables>
template<usize Align>
void memory_resource<Tag, Tunables>::deallocate_array_fastpath(void* p, usize bytes) noexcept
{
    if constexpr (has_slabs)
    {
        const auto _ = check_thread_collision();
        if (Align <= 16 && bytes <= num_pool_pointer_copies * 16) [[likely]]
        {
            if constexpr (has_array_caches)
            {
                return deallocate_small_array(_small_array_caches[(bytes + 15) / 16], p);
            }
            else
            {
                pool_type* const pool = find_array_size_class_pool(bytes);
                fm_debug3_assert(pool);
                return pool->deallocate_array_buffer(*pool, p);
            }
        }
        else if (bytes <= detail::max_array_size_class_bytes) [[likely]]
        {
            const u32 index = array_size_class_index<Align>(bytes);
            if (index != (u32)-1) [[likely]]
            {
                [[assume(Align > 16 || index >= num_pool_pointer_copies)]];
                pool_type* const pool = Align <= 16 ? find_size_class_pool(index) : find_pool(index);
                fm_debug3_assert(pool);
                return pool->deallocate_array_buffer(*pool, p);
            }
        }
    }
    deallocate_array_slowpath<Align>(p, bytes);
}

template<typename Tag, tunables Tunables>
template<usize Align>
void memory_resource<Tag, Tunables>::deallocate_array_slowpath(void* p, usize bytes) noexcept
{
    const auto _ = check_thread_collision();
    const u32 index = bytes <= detail::max_array_size_class_bytes ? array_size_class_index<Align>(bytes) : (u32)-1;
    if (index != (u32)-1)
    {
        pool_type* const pool = find_pool(index);
        fm_debug3_assert(pool);
        if constexpr (!has_slabs)
        {
            deallocate_without_slabs(pool, p, bytes, min_buffer_alignment<Align>);
            atomic_fetch_sub(&detail::num_allocated_buffers_without_slabs(pool->s), 1u, memory_order::relaxed);
        }
        else
            pool->deallocate_array_buffer(*pool, p);
    }
    else if constexpr (!has_slabs)
    {
        u32 old;
        if constexpr (Tunables.thread_model == thread_model::single_threaded)
            old = _num_allocated_large_buffers--;
        else
            old = atomic_fetch_sub(&_num_allocated_large_buffers, 1u, memory_order::relaxed);
        fm_assert(old > 0);
        deallocate_without_slabs(nullptr, p, bytes, min_buffer_alignment<Align>);
    }
    else if (bytes > Tunables.max_array_extent_bytes / 16 * 16)
    {
        u32 old;
        fm_assert(atomic_load(&_arena.reservation_state, memory_order::acquire) != 2 ||
                  (uptr)p - (uptr)_arena.memory.data() >= _arena.memory.size());
        if constexpr (Tunables.thread_model == thread_model::single_threaded)
            old = _num_allocated_large_buffers--;
        else
            old = atomic_fetch_sub(&_num_allocated_large_buffers, 1u, memory_order::relaxed);
        fm_assert(old > 0);
        detail::deallocate_large_buffer(p, bytes);
    }
    else
    {
        const u32 extent_bytes = (u32)(bytes + 15) / 16 * 16;
        const usize offset = (usize)((uptr)p - (uptr)_arena.base);
        fm_assert(offset % 16 == 0 && offset / 16 < _arena.max_bump_offset);
        detail::deallocate_extent<Tunables.thread_model, Tunables.decommit_policy>(
            _arena, (u32)(offset / 16), extent_bytes, detail::arena::array_extent_marker, (u32)bytes);
    }
}

template<typename Tag, tunables Tunables>
template<usize Align>
void* memory_resource<Tag, Tunables>::reallocate_array(void* p, usize old_bytes, usize bytes) noexcept
    requires (std::has_single_bit(Align) && Align <= max_alignment)
{
    if constexpr (has_slabs)
        if (old_bytes <= detail::max_array_size_class_bytes && bytes <= detail::max_array_size_class_bytes)
        {
            const u32 index = array_size_class_index<Align>(bytes);
            if (index != (u32)-1 && index == array_size_class_index<Align>(old_bytes))
            {
                const auto _ = check_thread_collision();
                mark_array_freed<Align>(p, old_bytes);
                mark_array_allocated<Align>(p, bytes);
                detail::poison_memory_region(p, detail::array_size_class_bytes(bytes, Align));
                detail::unpoison_memory_region(p, bytes);
                return p;
            }
        }
    void* const q = allocate_array<Align>(bytes);
    std::memcpy(q, p, old_bytes < bytes ? old_bytes : bytes);
    deallocate_array<Align>(p, old_bytes);
    return q;
}

template<typename Tag, tunables Tunables>
void memory_resource<Tag, Tunables>::release_unused_memory() noexcept
{
    const auto _ = check_thread_collision();
    if constexpr (has_slabs)
    {
        if constexpr (has_thread_cache)
            for_each_pool([](pool_type* pool) {
                if (detail::thread_cache_bin* const bin = find_thread_cache_bin(*pool))
                {
                    detail::free_buffers_of_thread_cache_bin(*pool, *bin);
                    detail::return_owned_slabs_to_pool(*pool, *bin);
                }
            });
        detail::release_unused_memory<Tunables.thread_model, Tunables.decommit_policy>(_arena);
    }
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
u32 memory_resource<Tag, Tunables>::num_allocated_buffers() noexcept
{
    const auto _ = check_thread_collision();
    constexpr u32 index = size_class_index(Size, Align);
    static_assert(index != (u32)-1);
    pool_type* const pool = find_pool<Size, Align, T>();
    if (!pool)
        return 0;
    else if (!has_slabs)
        return atomic_load(&detail::num_allocated_buffers_without_slabs(pool->s), memory_order::relaxed);
    else
    {
        if constexpr (has_thread_cache)
        {
            free_cached_buffers_of_calling_thread(*pool);
            return detail::num_allocated_buffers_with_thread_owned_slabs(*pool);
        }
        else
        {
            if constexpr (has_array_caches)
                detail::free_cached_arrays(*pool);
            return detail::num_allocated_buffers(pool->s);
        }
    }
}

template<typename Tag, tunables Tunables>
void memory_resource<Tag, Tunables>::free_pending_extents() noexcept
{
    if constexpr (Tunables.thread_model == thread_model::multi_threaded)
        // An empty list doesn't show that its extents are freed, since the lock's holder empties it first.
        if (atomic_load(&_arena.reservation_state, memory_order::acquire))
            detail::decommit_free_extents_if_due<Tunables.thread_model, Tunables.decommit_policy>(_arena);
}

template<typename Tag, tunables Tunables>
u32 memory_resource<Tag, Tunables>::num_allocated_buffers() noexcept
{
    const auto _ = check_thread_collision();
    free_pending_extents();
    u32 ret = atomic_load(&_num_allocated_large_buffers, memory_order::relaxed) +
              atomic_load(&_arena.num_allocated_array_extents, memory_order::relaxed);
    for_each_pool([&ret](pool_type* pool) {
        if constexpr (!has_slabs)
            ret += atomic_load(&detail::num_allocated_buffers_without_slabs(pool->s), memory_order::relaxed);
        else if constexpr (has_thread_cache)
        {
            free_cached_buffers_of_calling_thread(*pool);
            ret += detail::num_allocated_buffers_with_thread_owned_slabs(*pool);
        }
        else
        {
            if constexpr (has_array_caches)
                detail::free_cached_arrays(*pool);
            ret += detail::num_allocated_buffers(pool->s);
        }
    });
    return ret;
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
u32 memory_resource<Tag, Tunables>::num_committed_slabs() noexcept requires (has_slabs)
{
    const auto _ = check_thread_collision();
    constexpr u32 index = size_class_index(Size, Align);
    static_assert(index != (u32)-1);
    pool_type* const pool = find_pool<Size, Align, T>();
    if (!pool)
        return 0;
    else
    {
        if constexpr (has_thread_cache)
        {
            free_cached_buffers_of_calling_thread(*pool);
            detail::lock_pool(pool->s);
        }
        else if constexpr (has_array_caches)
            detail::free_cached_arrays(*pool);
        const u32 ret = pool->s.num_slabs_created - pool->s.num_given_back_slabs;
        if constexpr (has_thread_cache)
            detail::unlock_pool(pool->s);
        return ret;
    }
}

template<typename Tag, tunables Tunables>
u32 memory_resource<Tag, Tunables>::num_allocated_large_buffers() const noexcept
{
    return atomic_load(&_num_allocated_large_buffers, memory_order::relaxed);
}

template<typename Tag, tunables Tunables>
const detail::arena& memory_resource<Tag, Tunables>::arena() const noexcept
{
    return _arena;
}

template<typename Tag, tunables Tunables>
template<usize Size, usize Align, typename T>
const detail::pool_state<Tunables.thread_model>* memory_resource<Tag, Tunables>::pool_state() const noexcept
{
    constexpr u32 index = size_class_index(Size, Align);
    static_assert(index != (u32)-1);
    const pool_type* const pool = find_pool<Size, Align, T>();
    return pool ? &pool->s : nullptr;
}

template<typename T, typename Resource>
void* allocator<T, Resource>::allocate() const noexcept requires (alignof(T) <= Resource::max_alignment)
{
    return _resource->template allocate<sizeof(T), alignof(T), T>();
}

template<typename T, typename Resource>
void allocator<T, Resource>::deallocate(void* p) const noexcept requires (alignof(T) <= Resource::max_alignment)
{
    _resource->template deallocate<sizeof(T), alignof(T), T>(p);
}

template<typename T, typename Resource>
template<typename... Xs>
T* allocator<T, Resource>::construct(Xs&&... xs) const noexcept(std::is_nothrow_constructible_v<T, Xs...>)
    requires (alignof(T) <= Resource::max_alignment)
{
    void* const p = allocate();
    T* ret;
    if constexpr (std::is_nothrow_constructible_v<T, Xs...>)
        ret = construct_at(static_cast<T*>(p), forward<Xs>(xs)...);
    else
        try {
            ret = construct_at(static_cast<T*>(p), forward<Xs>(xs)...);
        } catch (...) {
            deallocate(p);
            throw;
        }
    return ret;
}

template<typename T, typename Resource>
template<typename... Xs>
T* allocator<T, Resource>::construct_with_braces(Xs&&... xs) const
    noexcept(noexcept(::new (std::declval<void*>()) T{std::declval<Xs>()...}))
    requires (alignof(T) <= Resource::max_alignment)
{
    void* const p = allocate();
    T* ret;
    if constexpr (noexcept(::new (std::declval<void*>()) T{std::declval<Xs>()...}))
        ret = ::new (p) T{forward<Xs>(xs)...};
    else
        try {
            ret = ::new (p) T{forward<Xs>(xs)...};
        } catch (...) {
            deallocate(p);
            throw;
        }
    return ret;
}

template<typename T, typename Resource>
void allocator<T, Resource>::destroy(T* p) const noexcept(std::is_nothrow_destructible_v<T>)
    requires (alignof(T) <= Resource::max_alignment)
{
    if (!p)
        return;
    _resource->template check_object_allocated<sizeof(T), alignof(T), T>(p);
    if constexpr (std::is_nothrow_destructible_v<T>)
        destroy_at(p);
    else
        try {
            destroy_at(p);
        } catch (...) {
            deallocate(p);
            throw;
        }
    deallocate(p);
}

template<typename T, typename Resource>
u32 allocator<T, Resource>::num_allocated_buffers() const noexcept
{
    return _resource->template num_allocated_buffers<sizeof(T), alignof(T), T>();
}

template<typename T, typename Resource>
u32 allocator<T, Resource>::num_committed_slabs() const noexcept
    requires (Resource::tunables.buffer_source == buffer_source::slabs)
{
    return _resource->template num_committed_slabs<sizeof(T), alignof(T), T>();
}

template<typename T, typename Resource>
Resource* allocator<T, Resource>::resource() const noexcept
{
    return _resource;
}

} // namespace floormat::slab
