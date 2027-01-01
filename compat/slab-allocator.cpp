#include "slab-allocator.inl"
#include "event-count.hpp"
#include "start-lifetime-as.hpp"
#include "thread-id.hpp"
#include "virtual-memory.hpp"
#include <bit>
#include <cstdlib>
#include <new>
#include <utility>

namespace floormat::slab::detail {

namespace {

constexpr u32 page_bytes = pool_constants::page_bytes;

constinit u32 num_pool_per_type_indexes = 0;
constinit Spinlock pool_per_type_index_lock;

// Guards the list of pools by key, the bin lists of pools, thread_cache::bins and next_slab_owner_id.
// A thread that holds it must not lock a pool, because a pool's lock is taken first.
constinit Spinlock thread_cache_lock;
constinit pool_state<thread_model::multi_threaded>* first_pool_by_thread_cache_key = nullptr;
constinit u32 next_slab_owner_id = owned_by_pool + 1;
constinit EventCount bin_unlinked_by_exiting_thread;

// Gives the slabs of bin, which is pool's, to the pool. No other thread may use bin meanwhile.
void abandon_owned_slabs(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept;

// Removes bin from its pool's list and its thread's array. The caller holds thread_cache_lock.
void unlink_thread_cache_bin(thread_cache_bin& bin)
{
    pool_state<thread_model::multi_threaded>& s = bin.pool->s;
    if (bin.prev_of_pool)
        bin.prev_of_pool->next_of_pool = bin.next_of_pool;
    else
        s.first_thread_cache_bin = bin.next_of_pool;
    if (bin.next_of_pool)
        bin.next_of_pool->prev_of_pool = bin.prev_of_pool;
    bin.cache->bins[s.thread_cache_key] = nullptr;
}

// Frees the calling thread's cached buffers and its bins when the thread exits.
struct thread_cache_cleanup
{
    ~thread_cache_cleanup() noexcept;
};

thread_cache_cleanup::~thread_cache_cleanup() noexcept
{
    thread_cache& cache = current_thread_cache;
    for (u32 i = 0; i < cache.num_bins; i++)
    {
        thread_cache_lock.lock();
        thread_cache_bin* const bin = cache.bins[i];
        if (bin)
            bin->is_thread_exiting = true;
        thread_cache_lock.unlock();
        if (bin)
        {
            // The pool outlives this, because its destruction waits until bin is unlinked.
            free_buffers_of_thread_cache_bin(*bin->pool, *bin);
            abandon_owned_slabs(*bin->pool, *bin);
            thread_cache_lock.lock();
            unlink_thread_cache_bin(*bin);
            thread_cache_lock.unlock();
            bin_unlinked_by_exiting_thread.notify_all();
            delete bin;
        }
    }
    delete[] cache.bins;
    cache = {};
    cache.is_shutting_down = true;
}

usize round_up(usize x, usize multiple) { return (x + multiple - 1) / multiple * multiple; }

u64 mask_trailing_ones(u32 n) { return n ? ~u64{0} >> (64 - n) : 0; }

constexpr owned_slab_state state_without_owned_slabs = {
    .current_slab_record = nullptr, .first_buffer_address_of_current_slab = nullptr, .current_slab = (u32)-1,
    .first_owned_slab = (u32)-1, .record_of_last_deallocation = nullptr,
    .first_buffer_address_of_last_deallocation = nullptr, .slab_of_last_deallocation = 0,
    .slab_bytes_of_last_deallocation = 0, .net_allocated_buffers = 0, .num_kept_empty_slabs = 0,
    .num_listed_slabs = 0, .num_slabs_chosen_since_last_return = 0, .num_slab_creations_at_last_return = 0,
    .num_slab_adoptions_at_last_return = 0,
};

template<u32 NumWords>
slab_ownership_record<NumWords>* ownership_records(pool_state<thread_model::multi_threaded>& s)
{
    return static_cast<slab_ownership_record<NumWords>*>(s.ownership_records);
}

template<u32 NumWords>
bool has_free_buffer(const slab_free_bitmap<NumWords>& f)
{
    if constexpr (NumWords > 1)
        return f.summary != 0;
    else
        return f.words[0] != 0;
}

// Commits the pages holding slab's bitmap in the header array at region_offset.
// The bitmaps below it must be committed.
template<thread_model ThreadModel>
void commit_pages_holding_bitmap(pool_state<ThreadModel>& s, u32 region_offset, u32 element_bytes, u32 slab)
{
    const usize first = (usize)region_offset + (usize)slab * element_bytes;
    const usize begin = slab ? round_up(first, page_bytes) : first / page_bytes * page_bytes;
    const usize end = round_up(first + element_bytes, page_bytes);
    if (begin < end)
        s.header_memory.commit(begin, end - begin);
}

template<thread_model ThreadModel>
bool is_slab_bitmap_page_committed(const pool_state<ThreadModel>& s, const u64* word)
{
    const u32 page = (u32)((uptr)word - (uptr)s.header_memory.data()) / page_bytes;
    return (atomic_load(&s.committed_slab_bitmap_pages[page / 64], memory_order::acquire) &
            u64{1} << (page % 64)) != 0;
}

template<thread_model ThreadModel>
void commit_slab_bitmap_page(pool_state<ThreadModel>& s, const u64* word)
{
    if (!is_slab_bitmap_page_committed(s, word))
    {
        const u32 page = (u32)((uptr)word - (uptr)s.header_memory.data()) / page_bytes;
        s.header_memory.commit((usize)page * page_bytes, page_bytes);
        (void)start_lifetime_as_array<u64>(s.header_memory.data() + (usize)page * page_bytes, page_bytes / 8);
        atomic_fetch_or(&s.committed_slab_bitmap_pages[page / 64], u64{1} << (page % 64), memory_order::release);
    }
}

// The levels must lie in the pages that committed_slab_bitmap_pages tracks.
template<thread_model ThreadModel>
void set_bit_with_summaries([[maybe_unused]] pool_state<ThreadModel>& s, u64* const* levels, u32 num_levels, u32 i)
{
    for (u32 level = 0; level < num_levels; level++, i /= 64)
    {
        u64* const word = &levels[level][i / 64];
        fm_debug3_assert(is_slab_bitmap_page_committed(s, word));
        const u64 old = *word;
        *word = old | u64{1} << (i % 64);
        if (old)
            break;
    }
}

void clear_bit_with_summaries(u64* const* levels, u32 num_levels, u32 i)
{
    for (u32 level = 0; level < num_levels; level++, i /= 64)
    {
        u64& word = levels[level][i / 64];
        word &= ~(u64{1} << (i % 64));
        if (word)
            break;
    }
}

u32 find_lowest_set_bit(u64* const* levels, u32 num_levels)
{
    if (!levels[num_levels - 1][0])
        return (u32)-1;
    else
    {
        u32 i = 0;
        for (u32 level = num_levels; level-- > 0; )
            i = i * 64 + (u32)std::countr_zero(levels[level][i]);
        return i;
    }
}

template<u32 NumWords>
bool is_slab_empty(const pool_constants& P, const slab_free_bitmap<NumWords>& f, u32 slab)
{
    if constexpr (NumWords > 1)
        return f.num_allocated_buffers == 0;
    else
    {
        const u32 num_buffers = slab ? P.num_buffers_per_slab : P.num_buffers_in_first_slab;
        return f.words[0] == mask_trailing_ones(num_buffers);
    }
}

template<thread_model ThreadModel>
void clear_lowest_nonfull_slab(pool_state<ThreadModel>& s)
{
    if constexpr (ThreadModel == thread_model::multi_threaded)
        s.lowest_nonfull_slab = (u32)-1;
    else
    {
        s.free_bitmap_of_lowest_nonfull_slab = nullptr;
        s.first_buffer_address_of_lowest_nonfull_slab = nullptr;
        s.lowest_nonfull_slab_unit = (u32)-1;
    }
}

// unit is slab's bit in nonfull_slab_bitmap.
template<thread_model ThreadModel>
void set_lowest_nonfull_slab([[maybe_unused]] const pool_constants& P, pool_state<ThreadModel>& s, u32 slab, u32 unit)
{
    if constexpr (ThreadModel == thread_model::multi_threaded)
        s.lowest_nonfull_slab = slab;
    else
    {
        void* const f = static_cast<char*>(s.free_bitmaps) + (usize)slab * P.free_bitmap_bytes;
        // first_buffer_offset is the first member of slab_free_bitmap<N> for every N.
        const u32 first_buffer_offset = *static_cast<const u32*>(f);
        s.free_bitmap_of_lowest_nonfull_slab = f;
        s.first_buffer_address_of_lowest_nonfull_slab = s.arena_base + (usize)first_buffer_offset * 16;
    }
    s.lowest_nonfull_slab_unit = unit;
}

template<thread_model ThreadModel>
u32 slab_at_unit(const pool_state<ThreadModel>& s, u32 unit)
{
    if constexpr (ThreadModel == thread_model::multi_threaded)
        return atomic_load(&s.pagemap[unit], memory_order::relaxed) >> arena::num_extent_start_bits;
    else
        return s.pagemap[unit] >> arena::num_extent_start_bits;
}

// Does the work of remove_from_nonfull_slab_bitmap() when unit's word of level 0 has no other bit set.
// Inlining its loops there would make every call save a register.
[[fm_noinline]]
void remove_only_nonfull_slab_in_word(const pool_constants& P, pool_state<thread_model::single_threaded>& s, u32 unit)
{
    u32 i = unit, level = 0;
    u64 word;
    do
    {
        u64& w = s.nonfull_slab_bitmap[level][i / 64];
        w &= ~(u64{1} << (i % 64));
        word = w;
        i /= 64;
    }
    while (!word && ++level < P.num_nonfull_slab_bitmap_levels);
    if (unit == s.lowest_nonfull_slab_unit)
    {
        if (!word)
            clear_lowest_nonfull_slab(s);
        else
        {
            // No slab below unit has a free buffer, so the next one is the lowest under word.
            i = i * 64 + (u32)std::countr_zero(word);
            while (level-- > 0)
                i = i * 64 + (u32)std::countr_zero(s.nonfull_slab_bitmap[level][i]);
            fm_debug3_assert(i == find_lowest_set_bit(s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels));
            set_lowest_nonfull_slab(P, s, slab_at_unit(s, i), i);
        }
    }
}

template<thread_model ThreadModel>
void add_to_emptied_slab_bytes(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab)
{
    const usize bytes = slab ? P.slab_bytes : P.first_slab_bytes;
    if constexpr (ThreadModel == thread_model::multi_threaded)
        atomic_fetch_add(&s.arena->emptied_slab_bytes, bytes, memory_order::relaxed);
    else
        s.arena->emptied_slab_bytes += bytes;
}

template<thread_model ThreadModel>
void subtract_from_emptied_slab_bytes(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab)
{
    const usize bytes = slab ? P.slab_bytes : P.first_slab_bytes;
    usize& n = s.arena->emptied_slab_bytes;
    [[maybe_unused]] usize old;
    if constexpr (ThreadModel == thread_model::multi_threaded)
        old = atomic_fetch_sub(&n, bytes, memory_order::relaxed);
    else
        old = std::exchange(n, n - bytes);
    fm_debug3_assert(old >= bytes);
}

template<u32 NumWords, thread_model ThreadModel>
void give_back_slab(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab)
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[slab];
    remove_from_nonfull_slab_bitmap(P, s, nonfull_slab_bitmap_index(f.first_buffer_offset));
    deallocate_extent<ThreadModel>(*s.arena, f.first_buffer_offset, slab ? P.slab_bytes : P.first_slab_bytes,
                                   slab);
    f.first_buffer_offset = (u32)-1;
    if (s.kept_empty_slab == slab)
        s.kept_empty_slab = (u32)-1;
    if constexpr (ThreadModel == thread_model::multi_threaded)
    {
        ownership_records<NumWords>(s)[slab].first_buffer_offset = (u32)-1;
        s.needs_decommit_check = 1;
    }
    else
    {
        if (s.slab_of_last_deallocation == slab)
            s.slab_bytes_of_last_deallocation = 0;
        for (u32 i = 0; i < s.num_small_array_caches; i++)
            if (s.small_array_caches[i].slab_of_last_deallocation == slab)
                s.small_array_caches[i].slab_bytes_of_last_deallocation = 0;
    }
    if (s.emptied_slab_bitmap[0][slab / 64] & u64{1} << (slab % 64))
        subtract_from_emptied_slab_bytes(P, s, slab);
    clear_bit_with_summaries(s.emptied_slab_bitmap, P.num_given_back_slab_bitmap_levels, slab);
    set_bit_with_summaries(s, s.given_back_slab_bitmap, P.num_given_back_slab_bitmap_levels, slab);
    s.num_given_back_slabs++;
}

template<thread_model ThreadModel>
void commit_bitmap_pages(pool_state<ThreadModel>& s, u64* const* levels, u32 num_levels, u32 i)
{
    for (u32 level = 0; level < num_levels; level++, i /= 64)
        commit_slab_bitmap_page(s, &levels[level][i / 64]);
}

template<u32 NumWords, thread_model ThreadModel>
void create_slab(const pool_constants& P, pool_state<ThreadModel>& s)
{
    constexpr bool is_multi_threaded = ThreadModel == thread_model::multi_threaded;
    u32 k;
    const bool all_slab_indexes_in_use = !s.num_given_back_slabs;
    if (!all_slab_indexes_in_use)
    {
        k = find_lowest_set_bit(s.given_back_slab_bitmap, P.num_given_back_slab_bitmap_levels);
        clear_bit_with_summaries(s.given_back_slab_bitmap, P.num_given_back_slab_bitmap_levels, k);
    }
    else
    {
        k = s.num_slabs_created;
        if (k == P.max_slabs) [[unlikely]]
            fm_abort("slab::memory_resource: %zu-byte reservation used up", s.arena->arena_reservation_bytes);
    }
    if constexpr (is_multi_threaded)
    {
        atomic_store(&s.is_slab_creation_in_progress, 1u, memory_order::relaxed);
        unlock_pool(s);
    }
    if (all_slab_indexes_in_use)
    {
        commit_pages_holding_bitmap(s, P.free_bitmap_offset, P.free_bitmap_bytes, k);
        if constexpr (is_multi_threaded)
            commit_pages_holding_bitmap(s, P.ownership_record_offset,
                                        (u32)sizeof(slab_ownership_record<NumWords>), k);
    }
    // Buffers get at least the alignment they would have in a slab starting a cache line.
    constexpr u32 line_bytes = (u32)hardware_constructive_interference_size;
    static_assert(std::has_single_bit(line_bytes));
    const u32 buffer_bytes_alignment = u32{1} << std::countr_zero(P.buffer_bytes);
    u32 alignment = buffer_bytes_alignment < line_bytes ? buffer_bytes_alignment : line_bytes;
    if (P.buffer_align > alignment)
        alignment = P.buffer_align;
    const u32 slab_bytes = k ? P.slab_bytes : P.first_slab_bytes;
    const u32 first = allocate_extent<ThreadModel>(*s.arena, slab_bytes, alignment, k);
    poison_memory_region(s.arena_base + (usize)first * 16, slab_bytes);
    commit_bitmap_pages(s, s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels,
                        nonfull_slab_bitmap_index(first));
    commit_bitmap_pages(s, s.given_back_slab_bitmap, P.num_given_back_slab_bitmap_levels, k);
    commit_bitmap_pages(s, s.emptied_slab_bitmap, P.num_given_back_slab_bitmap_levels, k);
    if constexpr (is_multi_threaded)
        lock_pool(s);

    auto* const f = construct_at(static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps) + k);
    fm_debug3_assert(P.free_bitmap_bytes == sizeof(*f));
    f->first_buffer_offset = first;
    const u32 b = k ? P.num_buffers_per_slab : P.num_buffers_in_first_slab;
    for (u32 w = 0; w < NumWords; w++)
        f->words[w] = b >= (w + 1) * 64 ? ~u64{0} : b > w * 64 ? mask_trailing_ones(b - w * 64) : 0;
    if constexpr (NumWords > 1)
    {
        f->summary = mask_trailing_ones((b + 63) / 64);
        f->num_allocated_buffers = 0;
    }
    if constexpr (is_multi_threaded)
    {
        if (all_slab_indexes_in_use)
        {
            // Deallocations without the pool's lock read it.
            atomic_store(&s.num_slabs_created, k + 1, memory_order::relaxed);
            // A reused index keeps its record, which a thread that freed into its earlier slab may still read.
            atomic_store(&construct_at(ownership_records<NumWords>(s) + k)->owner, owned_by_pool,
                         memory_order::relaxed);
        }
        ownership_records<NumWords>(s)[k].first_buffer_offset = first;
        atomic_store(&s.num_slab_creations, s.num_slab_creations + 1, memory_order::relaxed);
    }
    else if (all_slab_indexes_in_use)
        s.num_slabs_created = k + 1;
    if constexpr (!is_multi_threaded)
        fm_debug3_assert(!s.free_bitmap_of_lowest_nonfull_slab);
    add_to_nonfull_slab_bitmap(P, s, k, nonfull_slab_bitmap_index(first));
    if (!all_slab_indexes_in_use)
        s.num_given_back_slabs--;
    if constexpr (is_multi_threaded)
    {
        atomic_store(&s.is_slab_creation_in_progress, 0u, memory_order::release);
        // Flushes while the pool was unlocked may have freed buffers in a lower slab.
        if (s.lowest_nonfull_slab != k && is_slab_empty(P, *f, k))
        {
            if (P.is_empty_slab_given_back)
                maybe_give_back_empty_slab<NumWords>(P, s, k);
            else
                add_to_emptied_slab_bitmap(P, s, k);
        }
    }
}

// Returns the slab holding p, a buffer of the pool.
template<thread_model ThreadModel>
[[fm_always_inline]] u32 find_buffer_slab(const pool_state<ThreadModel>& s, const void* p)
{
    constexpr u32 bytes_per_pagemap_entry = arena::bytes_per_pagemap_entry;
    constexpr u32 extent_start_mask = (1u << arena::num_extent_start_bits) - 1;
    const usize offset = (usize)((uptr)p - (uptr)s.arena_base);
    // Asserting offset / 16 < (u32)-1 directly trips -Wtautological-value-range-compare on 32-bit.
    const usize offset_in_16_byte_units = offset / 16;
    fm_assert(offset_in_16_byte_units < (u32)-1);
    const u32 unit = (u32)(offset / bytes_per_pagemap_entry);
    u32 entry = atomic_load(&s.pagemap[unit], memory_order::relaxed);
    if ((entry & extent_start_mask) && offset % bytes_per_pagemap_entry >= (entry & extent_start_mask) * 16)
        entry = atomic_load(&s.pagemap[unit + 1], memory_order::relaxed);
    const u32 k = entry >> arena::num_extent_start_bits;
    fm_assert(k < atomic_load(&s.num_slabs_created, memory_order::relaxed));
    return k;
}

// Returns the index in slab k of p, a buffer of that slab.
template<u32 NumWords>
[[fm_always_inline]] u32 find_buffer_index(const pool_constants& P, const pool_state<thread_model::multi_threaded>& s,
                                           u32 k, const void* p)
{
    const usize offset = (usize)((uptr)p - (uptr)s.arena_base);
    // first_buffer_offset changes only while the slab holds no allocated buffer, so the pool's lock isn't needed.
    const u32 first_buffer_offset =
        static_cast<const slab_ownership_record<NumWords>*>(s.ownership_records)[k].first_buffer_offset;
    const u64 offset_in_slab = (u64)offset - (u64)first_buffer_offset * 16;
    fm_assert(offset_in_slab < (k ? P.slab_bytes : P.first_slab_bytes));
    const u32 i = (u32)((offset_in_slab * P.buffer_index_multiplier) >> 32);
    fm_assert(i * P.buffer_bytes == offset_in_slab);
    return i;
}

struct buffer_slab_and_index
{
    u32 slab, index;
};

// Returns the slab holding p, a buffer of the pool, and p's index in it.
template<u32 NumWords>
[[fm_always_inline]] buffer_slab_and_index find_buffer_slab_and_index(const pool_constants& P,
                                                                      const pool_state<thread_model::multi_threaded>& s,
                                                                      const void* p)
{
    const u32 k = find_buffer_slab(s, p);
    return {k, find_buffer_index<NumWords>(P, s, k, p)};
}

// Updates the pool's slab bitmaps after slab, whose free bitmap was_nonfull says had a free buffer before, gained
// free buffers. The caller holds the pool's lock.
template<u32 NumWords>
[[fm_always_inline]] void update_slab_bitmaps(const pool_constants& P, pool_state<thread_model::multi_threaded>& s,
                                              u32 slab, bool was_nonfull)
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[slab];
    if (!was_nonfull && has_free_buffer(f))
        add_to_nonfull_slab_bitmap(P, s, slab, nonfull_slab_bitmap_index(f.first_buffer_offset));
    if (is_slab_empty<NumWords>(P, f, slab))
    {
        if (P.is_empty_slab_given_back)
            maybe_give_back_empty_slab<NumWords>(P, s, slab);
        else if (!(s.emptied_slab_bitmap[0][slab / 64] & u64{1} << (slab % 64)))
            add_to_emptied_slab_bitmap(P, s, slab);
    }
}

// The caller holds the pool's lock.
template<u32 NumWords>
[[fm_always_inline]] void deallocate_buffer_in_slab_while_pool_locked(const pool_constants& P,
                                                                      pool_state<thread_model::multi_threaded>& s,
                                                                      u32 slab, u32 i) noexcept
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[slab];
    const u32 w = i / 64;
    const u64 mask = u64{1} << (i % 64);
    const u64 old = f.words[w];
    fm_assert(!(old & mask));
    f.words[w] = old | mask;
    bool had_free_buffer = old != 0;
    if constexpr (NumWords > 1)
    {
        had_free_buffer = f.summary != 0;
        f.summary |= u64{1} << w;
        f.num_allocated_buffers--;
    }
    s.num_allocated_buffers--;
    update_slab_bitmaps<NumWords>(P, s, slab, had_free_buffer);
}


// Copies all but first_buffer_offset, which is never set in an ownership record's bitmap.
template<u32 NumWords>
void copy_free_buffers(slab_free_bitmap<NumWords>& dest, const slab_free_bitmap<NumWords>& src)
{
    for (u32 w = 0; w < NumWords; w++)
        dest.words[w] = src.words[w];
    if constexpr (NumWords > 1)
    {
        dest.summary = src.summary;
        dest.num_allocated_buffers = src.num_allocated_buffers;
    }
}

template<u32 NumWords>
void mark_all_buffers_allocated(slab_free_bitmap<NumWords>& f, [[maybe_unused]] u32 num_buffers)
{
    for (u32 w = 0; w < NumWords; w++)
        f.words[w] = 0;
    if constexpr (NumWords > 1)
    {
        f.summary = 0;
        f.num_allocated_buffers = num_buffers;
    }
}

void add_to_net_allocated_buffers(owned_slab_state& o, u32 n)
{
    atomic_store(&o.net_allocated_buffers, atomic_load(&o.net_allocated_buffers, memory_order::relaxed) + n,
                 memory_order::relaxed);
}

void forget_slab_of_last_deallocation(owned_slab_state& o, const void* record)
{
    if (o.record_of_last_deallocation == record)
        o.slab_bytes_of_last_deallocation = 0;
}

// Moves the buffers in remote to f and returns how many there were.
template<u32 NumWords>
u32 collect_remote_deallocations(remote_deallocation_bitmap<NumWords>& remote, slab_free_bitmap<NumWords>& f)
{
    if constexpr (NumWords > 1)
    {
        u32 n = 0;
        for (u64 summary = atomic_exchange(&remote.summary, u64{0}, memory_order::acq_rel); summary;
             summary &= summary - 1)
        {
            const u32 w = (u32)std::countr_zero(summary);
            const u64 bits = atomic_exchange(&remote.words[w], u64{0}, memory_order::acq_rel);
            fm_assert(!(f.words[w] & bits));
            f.words[w] |= bits;
            if (bits)
                f.summary |= u64{1} << w;
            n += (u32)std::popcount(bits);
        }
        f.num_allocated_buffers -= n;
        return n;
    }
    else
    {
        const u64 bits = atomic_exchange(&remote.words[0], u64{0}, memory_order::acq_rel);
        fm_assert(!(f.words[0] & bits));
        f.words[0] |= bits;
        return (u32)std::popcount(bits);
    }
}

// The calling thread owns r's slab.
template<u32 NumWords>
void collect_flagged_remote_deallocations(slab_ownership_record<NumWords>& r, u32 slab_owner_id)
{
    if (atomic_load(&r.owner, memory_order::relaxed) & has_remote_deallocations_bit)
    {
        atomic_exchange(&r.owner, slab_owner_id, memory_order::acq_rel);
        collect_remote_deallocations<NumWords>(r.remote_deallocations, r.free_bitmap);
    }
}

// The caller holds the pool's lock, and slab is owned_by_pool.
template<u32 NumWords>
void collect_remote_deallocations_while_pool_locked(const pool_constants& P,
                                                    pool_state<thread_model::multi_threaded>& s, u32 slab)
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[slab];
    const bool was_nonfull = has_free_buffer(f);
    if (collect_remote_deallocations<NumWords>(ownership_records<NumWords>(s)[slab].remote_deallocations, f))
        update_slab_bitmaps<NumWords>(P, s, slab, was_nonfull);
}

// Moves slab's free buffers to the pool's bitmaps. The caller holds the pool's lock and stored owned_by_pool in
// the slab's owner word.
template<u32 NumWords>
void return_slab_while_pool_locked(const pool_constants& P, pool_state<thread_model::multi_threaded>& s, u32 slab)
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[slab];
    auto& r = ownership_records<NumWords>(s)[slab];
    fm_debug3_assert(!has_free_buffer(f));
    copy_free_buffers(f, r.free_bitmap);
    collect_remote_deallocations<NumWords>(r.remote_deallocations, f);
    update_slab_bitmaps<NumWords>(P, s, slab, false);
}

// Returns the pool's lowest nonfull slab, now owned by the calling thread. The caller holds the pool's lock.
template<u32 NumWords>
u32 adopt_lowest_nonfull_slab(const pool_constants& P, pool_state<thread_model::multi_threaded>& s,
                              u32 slab_owner_id)
{
    const u32 k = find_or_create_nonfull_slab<NumWords>(P, s);
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[k];
    auto& r = ownership_records<NumWords>(s)[k];
    fm_debug3_assert(atomic_load(&r.owner, memory_order::relaxed) == owned_by_pool);
    remove_from_nonfull_slab_bitmap(P, s, s.lowest_nonfull_slab_unit);
    if (s.kept_empty_slab == k)
        s.kept_empty_slab = (u32)-1;
    copy_free_buffers(r.free_bitmap, f);
    mark_all_buffers_allocated(f, k ? P.num_buffers_per_slab : P.num_buffers_in_first_slab);
    atomic_store(&r.owner, slab_owner_id, memory_order::relaxed);
    atomic_store(&s.num_slab_adoptions, s.num_slab_adoptions + 1, memory_order::relaxed);
    collect_remote_deallocations<NumWords>(r.remote_deallocations, r.free_bitmap);
    return k;
}

template<u32 NumWords>
void add_to_owned_slab_list(slab_ownership_record<NumWords>* R, owned_slab_state& o, u32 slab)
{
    R[slab].next_owned_slab = o.first_owned_slab;
    R[slab].prev_owned_slab = (u32)-1;
    if (o.first_owned_slab != (u32)-1)
        R[o.first_owned_slab].prev_owned_slab = slab;
    o.first_owned_slab = slab;
    o.num_listed_slabs++;
}

template<u32 NumWords>
void remove_from_owned_slab_list(slab_ownership_record<NumWords>* R, owned_slab_state& o, u32 slab)
{
    const u32 next = R[slab].next_owned_slab, prev = R[slab].prev_owned_slab;
    if (prev != (u32)-1)
        R[prev].next_owned_slab = next;
    else
        o.first_owned_slab = next;
    if (next != (u32)-1)
        R[next].prev_owned_slab = prev;
    o.num_listed_slabs--;
}

// Gives up the calling thread's ownership of r's slab when it has no free buffer after collecting remote
// deallocations, and returns true when it did.
template<u32 NumWords>
bool release_slab_if_full(slab_ownership_record<NumWords>& r, u32 slab_owner_id)
{
    while (!has_free_buffer(r.free_bitmap))
    {
        u32 owner = slab_owner_id;
        // Fails while a deallocating thread's flag is set, so no flagged deallocation stays uncollected.
        if (atomic_compare_exchange(&r.owner, owner, no_owner, memory_order::acq_rel))
            return true;
        else
        {
            atomic_exchange(&r.owner, slab_owner_id, memory_order::acq_rel);
            collect_remote_deallocations<NumWords>(r.remote_deallocations, r.free_bitmap);
        }
    }
    return false;
}

// Gives slab to the pool. It is neither the calling thread's current slab nor on its list.
template<u32 NumWords>
void return_owned_slab_to_pool(pool<thread_model::multi_threaded>& pool, owned_slab_state& o, u32 slab)
{
    auto& r = ownership_records<NumWords>(pool.s)[slab];
    forget_slab_of_last_deallocation(o, &r);
    lock_pool(pool.s);
    atomic_exchange(&r.owner, owned_by_pool, memory_order::acq_rel);
    return_slab_while_pool_locked<NumWords>(pool.P, pool.s, slab);
    unlock_pool(pool.s);
}

template<u32 NumWords>
void set_slab_of_last_deallocation(pool<thread_model::multi_threaded>& pool, owned_slab_state& o, u32 slab)
{
    if (pool.P.is_slab_of_last_deallocation_cached)
    {
        auto& r = ownership_records<NumWords>(pool.s)[slab];
        o.record_of_last_deallocation = &r;
        o.first_buffer_address_of_last_deallocation = pool.s.arena_base + (usize)r.first_buffer_offset * 16;
        o.slab_of_last_deallocation = slab;
        o.slab_bytes_of_last_deallocation = slab ? pool.P.slab_bytes : pool.P.first_slab_bytes;
    }
}

// Returns true when slab, which the calling thread emptied, stays on the thread's list. Once the thread keeps
// enough empty slabs, slab goes to the pool instead.
template<u32 NumWords>
bool keep_or_return_emptied_slab(pool<thread_model::multi_threaded>& pool, owned_slab_state& o, u32 slab)
{
    if (o.num_kept_empty_slabs < pool.P.max_kept_empty_owned_slabs)
    {
        o.num_kept_empty_slabs++;
        return true;
    }
    else
    {
        remove_from_owned_slab_list(ownership_records<NumWords>(pool.s), o, slab);
        return_owned_slab_to_pool<NumWords>(pool, o, slab);
        return false;
    }
}

// The calling thread owns slab, and buffer i of it is allocated. Returns false when slab, emptied and not the
// current slab, went back to the pool.
template<u32 NumWords>
[[fm_always_inline]] bool deallocate_buffer_in_owned_slab(pool<thread_model::multi_threaded>& pool,
                                                          owned_slab_state& o, u32 slab, u32 i)
{
    const pool_constants& P = pool.P;
    auto* const R = ownership_records<NumWords>(pool.s);
    auto& f = R[slab].free_bitmap;
    const u32 w = i / 64;
    const u64 mask = u64{1} << (i % 64);
    fm_assert(!(f.words[w] & mask));
    f.words[w] |= mask;
    if constexpr (NumWords > 1)
    {
        f.summary |= u64{1} << w;
        f.num_allocated_buffers--;
    }
    add_to_net_allocated_buffers(o, (u32)-1);
    // The current slab stays when empty, so allocating and freeing one buffer at a time takes no lock.
    if (&R[slab] != o.current_slab_record && is_slab_empty<NumWords>(P, f, slab))
        return keep_or_return_emptied_slab<NumWords>(pool, o, slab);
    else
        return true;
}

// Keeps slab, whose owner word the calling thread changed from no_owner to its id, unless it is full or empty.
template<u32 NumWords>
void keep_claimed_slab(pool<thread_model::multi_threaded>& pool, owned_slab_state& o, u32 slab, u32 slab_owner_id)
{
    auto* const R = ownership_records<NumWords>(pool.s);
    collect_remote_deallocations<NumWords>(R[slab].remote_deallocations, R[slab].free_bitmap);
    if (!release_slab_if_full(R[slab], slab_owner_id))
    {
        if (is_slab_empty<NumWords>(pool.P, R[slab].free_bitmap, slab))
            return_owned_slab_to_pool<NumWords>(pool, o, slab);
        else
            add_to_owned_slab_list(R, o, slab);
    }
}

// Tells slab's owner that bits of slab's remote_deallocation_bitmap are set. When no thread owns slab, the calling
// thread collects them. Without a bin, slab_owner_id is no_owner.
template<u32 NumWords>
void flag_or_collect_remote_deallocations(pool<thread_model::multi_threaded>& pool, thread_cache_bin* bin, u32 slab,
                                          u32 slab_owner_id)
{
    pool_state<thread_model::multi_threaded>& s = pool.s;
    auto& r = ownership_records<NumWords>(s)[slab];
    // Once the bits are set, another thread may collect them and the slab's index may be reused, so a slab claimed
    // here can be full.
    for (u32 owner = atomic_load(&r.owner, memory_order::acquire); !(owner & has_remote_deallocations_bit); )
        if (owner == no_owner && bin)
        {
            if (atomic_compare_exchange(&r.owner, owner, slab_owner_id, memory_order::acq_rel))
            {
                keep_claimed_slab<NumWords>(pool, bin->owned_slabs, slab, slab_owner_id);
                return;
            }
        }
        else if (owner == no_owner)
        {
            lock_pool(s);
            const bool is_claimed = atomic_compare_exchange(&r.owner, owner, owned_by_pool, memory_order::acq_rel);
            if (is_claimed)
                return_slab_while_pool_locked<NumWords>(pool.P, s, slab);
            unlock_pool(s);
            if (is_claimed)
                return;
        }
        else if (owner == owned_by_pool)
        {
            lock_pool(s);
            owner = atomic_load(&r.owner, memory_order::acquire);
            if (owner == owned_by_pool)
                collect_remote_deallocations_while_pool_locked<NumWords>(pool.P, s, slab);
            unlock_pool(s);
            if (owner == owned_by_pool)
                return;
        }
        else if (atomic_compare_exchange(&r.owner, owner, owner | has_remote_deallocations_bit,
                                         memory_order::acq_rel))
            return;
}

// Buffer i of slab, which another thread owns or owned, is allocated. Without a bin, slab_owner_id is no_owner.
template<u32 NumWords>
void deallocate_buffer_remotely(pool<thread_model::multi_threaded>& pool, thread_cache_bin* bin, u32 slab, u32 i,
                                u32 slab_owner_id)
{
    pool_state<thread_model::multi_threaded>& s = pool.s;
    auto& r = ownership_records<NumWords>(s)[slab];
    remote_deallocation_bitmap<NumWords>& d = r.remote_deallocations;
    const u32 w = i / 64;
    const u64 old = atomic_fetch_or(&d.words[w], u64{1} << (i % 64), memory_order::acq_rel);
    fm_assert(!(old & u64{1} << (i % 64)));
    if constexpr (NumWords > 1)
    {
        if (!(atomic_load(&d.summary, memory_order::acquire) & u64{1} << w))
            atomic_fetch_or(&d.summary, u64{1} << w, memory_order::acq_rel);
    }
    if (bin)
        add_to_net_allocated_buffers(bin->owned_slabs, (u32)-1);
    else
    {
        lock_pool(s);
        s.num_allocated_buffers--;
        unlock_pool(s);
    }
    flag_or_collect_remote_deallocations<NumWords>(pool, bin, slab, slab_owner_id);
}

// Frees the n buffers, allocated from slabs that other threads own or owned, and overwrites the array. One atomic
// instruction frees all that share a word of a slab's bitmap.
template<u32 NumWords>
[[fm_noinline]] void deallocate_buffers_remotely(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin,
                                                 buffer_slab_and_index* buffers, u32 n)
{
    auto* const R = ownership_records<NumWords>(pool.s);
    while (n)
    {
        const u32 slab = buffers[0].slab;
        u64 masks[NumWords]{}, summary = 0;
        u32 num_in_other_slabs = 0;
        for (u32 j = 0; j < n; j++)
            if (const auto [k, i] = buffers[j]; k == slab)
            {
                const u32 w = i / 64;
                const u64 mask = u64{1} << (i % 64);
                fm_assert(!(masks[w] & mask));
                masks[w] |= mask;
                summary |= u64{1} << w;
            }
            else
                buffers[num_in_other_slabs++] = {k, i};
        remote_deallocation_bitmap<NumWords>& d = R[slab].remote_deallocations;
        for (u64 x = summary; x; x &= x - 1)
        {
            const u32 w = (u32)std::countr_zero(x);
            const u64 old = atomic_fetch_or(&d.words[w], masks[w], memory_order::acq_rel);
            fm_assert(!(old & masks[w]));
        }
        if constexpr (NumWords > 1)
        {
            if (summary & ~atomic_load(&d.summary, memory_order::acquire))
                atomic_fetch_or(&d.summary, summary, memory_order::acq_rel);
        }
        add_to_net_allocated_buffers(bin.owned_slabs, num_in_other_slabs - n);
        flag_or_collect_remote_deallocations<NumWords>(pool, &bin, slab, current_thread_cache.slab_owner_id);
        n = num_in_other_slabs;
    }
}

bool is_slab_owned_by_other_thread(u32 owner, u32 slab_owner_id)
{
    const u32 id = owner & ~has_remote_deallocations_bit;
    return id != no_owner && id != owned_by_pool && id != slab_owner_id;
}

// Buffer i of slab is allocated. Without a bin, the calling thread owns no slab.
template<u32 NumWords>
void deallocate_buffer_in_slab(pool<thread_model::multi_threaded>& pool, thread_cache_bin* bin, u32 slab, u32 i)
{
    pool_state<thread_model::multi_threaded>& s = pool.s;
    auto* const R = ownership_records<NumWords>(s);
    const u32 id = bin ? current_thread_cache.slab_owner_id : no_owner;
    for (u32 owner = atomic_load(&R[slab].owner, memory_order::acquire); ; )
        if (bin && (owner & ~has_remote_deallocations_bit) == id)
        {
            if (deallocate_buffer_in_owned_slab<NumWords>(pool, bin->owned_slabs, slab, i))
                set_slab_of_last_deallocation<NumWords>(pool, bin->owned_slabs, slab);
            return;
        }
        else if (owner == no_owner && bin)
        {
            if (atomic_compare_exchange(&R[slab].owner, owner, id, memory_order::acq_rel))
            {
                // Threads whose remote deallocations aren't collected yet still have to flag the slab, and this
                // thread collects them then.
                add_to_owned_slab_list(R, bin->owned_slabs, slab);
                if (deallocate_buffer_in_owned_slab<NumWords>(pool, bin->owned_slabs, slab, i))
                    set_slab_of_last_deallocation<NumWords>(pool, bin->owned_slabs, slab);
                return;
            }
        }
        else if (owner == no_owner)
        {
            lock_pool(s);
            const bool is_claimed = atomic_compare_exchange(&R[slab].owner, owner, owned_by_pool,
                                                            memory_order::acq_rel);
            if (is_claimed)
            {
                return_slab_while_pool_locked<NumWords>(pool.P, s, slab);
                deallocate_buffer_in_slab_while_pool_locked<NumWords>(pool.P, s, slab, i);
            }
            unlock_pool(s);
            if (is_claimed)
                return;
        }
        else if (owner == owned_by_pool)
        {
            lock_pool(s);
            owner = atomic_load(&R[slab].owner, memory_order::acquire);
            if (owner == owned_by_pool)
                deallocate_buffer_in_slab_while_pool_locked<NumWords>(pool.P, s, slab, i);
            unlock_pool(s);
            if (owner == owned_by_pool)
                return;
        }
        else
            return deallocate_buffer_remotely<NumWords>(pool, bin, slab, i, id);
}

// Frees p and returns true, or returns false having changed nothing when p lies outside the slab of o's last
// deallocation, or when freeing it would empty that slab while it isn't the current one.
template<u32 NumWords>
[[fm_always_inline]] bool deallocate_buffer_in_owned_slab_of_last_deallocation(const pool_constants& P,
                                                                              owned_slab_state& o, void* p)
{
    const u64 offset_in_slab = (usize)((uptr)p - (uptr)o.first_buffer_address_of_last_deallocation);
    if (offset_in_slab >= o.slab_bytes_of_last_deallocation)
        return false;
    else
    {
        auto& f = static_cast<slab_ownership_record<NumWords>*>(o.record_of_last_deallocation)->free_bitmap;
        const u32 i = (u32)((offset_in_slab * P.buffer_index_multiplier) >> 32);
        fm_assert(i * P.buffer_bytes == offset_in_slab);
        const u32 w = i / 64;
        const u64 mask = u64{1} << (i % 64);
        const u64 old = f.words[w];
        fm_assert(!(old & mask));
        bool is_slab_emptied;
        if constexpr (NumWords > 1)
            is_slab_emptied = f.num_allocated_buffers == 1;
        else
        {
            const u32 num_buffers =
                o.slab_of_last_deallocation ? P.num_buffers_per_slab : P.num_buffers_in_first_slab;
            is_slab_emptied = (old | mask) == ~u64{0} >> (64 - num_buffers);
        }
        if (is_slab_emptied && o.record_of_last_deallocation != o.current_slab_record)
            return false;
        else
        {
            poison_memory_region(p, P.buffer_bytes);
            f.words[w] = old | mask;
            if constexpr (NumWords > 1)
            {
                f.summary |= u64{1} << w;
                f.num_allocated_buffers--;
            }
            add_to_net_allocated_buffers(o, (u32)-1);
            return true;
        }
    }
}

// Frees p, a buffer of pool, into its slab. Without a bin, the calling thread owns no slab of pool.
template<u32 NumWords>
[[fm_always_inline]] void deallocate_buffer_with_thread_owned_slabs(pool<thread_model::multi_threaded>& pool,
                                                                    thread_cache_bin* bin, void* p)
{
    if (!bin || !deallocate_buffer_in_owned_slab_of_last_deallocation<NumWords>(pool.P, bin->owned_slabs, p))
    {
        const auto [k, i] = find_buffer_slab_and_index<NumWords>(pool.P, pool.s, p);
        poison_memory_region(p, pool.P.buffer_bytes);
        deallocate_buffer_in_slab<NumWords>(pool, bin, k, i);
    }
}

// Returns true when the pool's ownership records may exceed the CPU's L2 cache.
template<u32 NumWords>
[[fm_always_inline]] bool has_records_exceeding_l2_cache(const pool_state<thread_model::multi_threaded>& s)
{
    constexpr u32 max_slabs_in_l2_cache = (512 << 10) / sizeof(slab_ownership_record<NumWords>);
    return atomic_load(&s.num_slabs_created, memory_order::relaxed) > max_slabs_in_l2_cache;
}

// Frees bin's first n buffers into their slabs after prefetching what that reads and writes. Otherwise the cache
// misses of each buffer start only after the compare-exchange that claims the slab of the one before.
template<u32 NumWords>
[[fm_noinline]] void prefetch_and_free_first_buffers(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin,
                                                     u32 n)
{
    const u32 id = current_thread_cache.slab_owner_id;
    auto* const R = ownership_records<NumWords>(pool.s);
    buffer_slab_and_index found[max_thread_cache_buffers];
    for (u32 j = 0; j < n; j++)
    {
        const u32 k = found[j].slab = find_buffer_slab(pool.s, bin.buffers[j]);
        __builtin_prefetch(&R[k].owner, 1);
    }
    for (u32 j = 0; j < n; j++)
    {
        const u32 k = found[j].slab;
        const u32 i = found[j].index = find_buffer_index<NumWords>(pool.P, pool.s, k, bin.buffers[j]);
        const u32 owner = atomic_load(&R[k].owner, memory_order::relaxed);
        // Prefetching another thread's bitmap would take its cache lines away from that thread.
        if (owner == no_owner || (owner & ~has_remote_deallocations_bit) == id) [[likely]]
        {
            __builtin_prefetch(&R[k], 1);
            __builtin_prefetch(&R[k].free_bitmap.words[i / 64], 1);
        }
    }
    u32 num_remote = 0;
    for (u32 j = 0; j < n; j++)
    {
        const auto [k, i] = found[j];
        if (is_slab_owned_by_other_thread(atomic_load(&R[k].owner, memory_order::acquire), id))
            found[num_remote++] = {k, i};
        else
            deallocate_buffer_in_slab<NumWords>(pool, &bin, k, i);
    }
    if (num_remote)
        deallocate_buffers_remotely<NumWords>(pool, bin, found, num_remote);
}

// Frees the first of the n poisoned buffers that lie in the slab of o's last deallocation, up to the first one
// outside it, and returns how many it freed.
template<u32 NumWords>
[[fm_always_inline]]
u32 deallocate_buffers_in_owned_slab_of_last_deallocation(pool<thread_model::multi_threaded>& pool,
                                                          owned_slab_state& o, void* const* buffers, u32 n)
{
    const pool_constants& P = pool.P;
    const uptr first_buffer_address = (uptr)o.first_buffer_address_of_last_deallocation;
    const u32 slab_bytes = o.slab_bytes_of_last_deallocation, buffer_bytes = P.buffer_bytes;
    const u64 multiplier = P.buffer_index_multiplier;
    u64 offset_in_slab = (usize)((uptr)buffers[0] - first_buffer_address);
    if (offset_in_slab >= slab_bytes)
        return 0;
    else
    {
        auto& f = static_cast<slab_ownership_record<NumWords>*>(o.record_of_last_deallocation)->free_bitmap;
        u32 num_freed = 0, w = (u32)((offset_in_slab * multiplier) >> 32) / 64;
        u64 word = f.words[w];
        do
        {
            const u32 i = (u32)((offset_in_slab * multiplier) >> 32);
            fm_assert(i * buffer_bytes == offset_in_slab);
            if constexpr (NumWords > 1)
                if (i / 64 != w)
                {
                    f.words[w] = word;
                    f.summary |= u64{1} << w;
                    w = i / 64;
                    word = f.words[w];
                }
            const u64 mask = u64{1} << (i % 64);
            fm_assert(!(word & mask));
            word |= mask;
            if (++num_freed == n)
                break;
            offset_in_slab = (usize)((uptr)buffers[num_freed] - first_buffer_address);
        }
        while (offset_in_slab < slab_bytes);
        f.words[w] = word;
        if constexpr (NumWords > 1)
        {
            f.summary |= u64{1} << w;
            f.num_allocated_buffers -= num_freed;
        }
        add_to_net_allocated_buffers(o, 0u - num_freed);
        const u32 slab = o.slab_of_last_deallocation;
        if (o.record_of_last_deallocation != o.current_slab_record && is_slab_empty<NumWords>(P, f, slab))
            keep_or_return_emptied_slab<NumWords>(pool, o, slab);
        return num_freed;
    }
}

// Frees the first of the n poisoned buffers that lie in slab, up to the first one outside it, and returns how
// many it freed. buffers[0] lies in slab, which another thread owns or owned.
template<u32 NumWords>
[[fm_noinline]] u32 deallocate_first_buffers_remotely(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin,
                                                      u32 slab, void* const* buffers, u32 n)
{
    const pool_constants& P = pool.P;
    auto& r = ownership_records<NumWords>(pool.s)[slab];
    remote_deallocation_bitmap<NumWords>& d = r.remote_deallocations;
    const uptr first_buffer_address = (uptr)pool.s.arena_base + (usize)r.first_buffer_offset * 16;
    const u32 slab_bytes = slab ? P.slab_bytes : P.first_slab_bytes, buffer_bytes = P.buffer_bytes;
    const u64 multiplier = P.buffer_index_multiplier;
    u64 offset_in_slab = (usize)((uptr)buffers[0] - first_buffer_address), word = 0, summary = 0;
    fm_assert(offset_in_slab < slab_bytes);
    u32 num_freed = 0, w = (u32)((offset_in_slab * multiplier) >> 32) / 64;
    const auto set_bits_of_word = [&] [[fm_always_inline]] {
        const u64 old = atomic_fetch_or(&d.words[w], word, memory_order::acq_rel);
        fm_assert(!(old & word));
        summary |= u64{1} << w;
    };
    do
    {
        const u32 i = (u32)((offset_in_slab * multiplier) >> 32);
        fm_assert(i * buffer_bytes == offset_in_slab);
        if constexpr (NumWords > 1)
            if (i / 64 != w)
            {
                set_bits_of_word();
                w = i / 64;
                word = 0;
            }
        const u64 mask = u64{1} << (i % 64);
        fm_assert(!(word & mask));
        word |= mask;
        if (++num_freed == n)
            break;
        offset_in_slab = (usize)((uptr)buffers[num_freed] - first_buffer_address);
    }
    while (offset_in_slab < slab_bytes);
    // The slab can be given back only after this, because word's buffers count as allocated until now.
    set_bits_of_word();
    if constexpr (NumWords > 1)
    {
        if (summary & ~atomic_load(&d.summary, memory_order::acquire))
            atomic_fetch_or(&d.summary, summary, memory_order::acq_rel);
    }
    add_to_net_allocated_buffers(bin.owned_slabs, 0u - num_freed);
    flag_or_collect_remote_deallocations<NumWords>(pool, &bin, slab, current_thread_cache.slab_owner_id);
    return num_freed;
}

// Frees bin's first n buffers into their slabs. Testing the slab of the last deallocation first mispredicts on
// randomly freed buffers, so it runs only when 3/4 of the first 8 lie within slab_bytes/4 of the one before.
template<u32 NumWords>
void free_first_buffers_of_thread_cache_bin(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin, u32 n)
{
    const u32 id = current_thread_cache.slab_owner_id;
    owned_slab_state& o = bin.owned_slabs;
    auto* const R = ownership_records<NumWords>(pool.s);
    buffer_slab_and_index remote_buffers[max_thread_cache_buffers];
    u32 num_remote = 0;
    const uptr max_pair_distance = pool.P.slab_bytes / 4;
    const u32 num_pairs = n > 8 ? 7 : n ? n - 1 : 0;
    u32 num_pairs_within_max_distance = 0;
    for (u32 j = 1; j <= num_pairs; j++)
        num_pairs_within_max_distance +=
            (uptr)bin.buffers[j] - (uptr)bin.buffers[j - 1] + max_pair_distance < 2 * max_pair_distance;
    if (pool.P.is_slab_of_last_deallocation_cached && num_pairs_within_max_distance * 4 >= num_pairs * 3)
        for (u32 j = 0; j < n; )
        {
            j += deallocate_buffers_in_owned_slab_of_last_deallocation<NumWords>(pool, o, bin.buffers + j, n - j);
            if (j < n)
            {
                const u32 k = find_buffer_slab(pool.s, bin.buffers[j]);
                const u32 owner = atomic_load(&R[k].owner, memory_order::acquire);
                if ((owner & ~has_remote_deallocations_bit) == id) [[likely]]
                {
                    set_slab_of_last_deallocation<NumWords>(pool, o, k);
                    // With a buffer outside slab k, the next iteration would free nothing and the loop never end.
                    fm_assert((usize)((uptr)bin.buffers[j] - (uptr)o.first_buffer_address_of_last_deallocation) <
                              o.slab_bytes_of_last_deallocation);
                }
                else if (is_slab_owned_by_other_thread(owner, id))
                    j += deallocate_first_buffers_remotely<NumWords>(pool, bin, k, bin.buffers + j, n - j);
                else
                {
                    const u32 i = find_buffer_index<NumWords>(pool.P, pool.s, k, bin.buffers[j]);
                    deallocate_buffer_in_slab<NumWords>(pool, &bin, k, i);
                    j++;
                }
            }
        }
    else if (has_records_exceeding_l2_cache<NumWords>(pool.s)) [[unlikely]]
        prefetch_and_free_first_buffers<NumWords>(pool, bin, n);
    else
        for (u32 j = 0; j < n; j++)
        {
            const auto [k, i] = find_buffer_slab_and_index<NumWords>(pool.P, pool.s, bin.buffers[j]);
            const u32 owner = atomic_load(&R[k].owner, memory_order::acquire);
            if ((owner & ~has_remote_deallocations_bit) == id) [[likely]]
                deallocate_buffer_in_owned_slab<NumWords>(pool, o, k, i);
            else if (is_slab_owned_by_other_thread(owner, id))
                remote_buffers[num_remote++] = {k, i};
            else
                deallocate_buffer_in_slab<NumWords>(pool, &bin, k, i);
        }
    if (num_remote) [[unlikely]]
        deallocate_buffers_remotely<NumWords>(pool, bin, remote_buffers, num_remote);
}

// Prefetches what allocating from the first slab on o's list reads and writes, and the links of the one after it.
template<u32 NumWords>
[[fm_noinline]] void prefetch_first_owned_slab(pool_state<thread_model::multi_threaded>& s, const owned_slab_state& o)
{
    if (const u32 k = o.first_owned_slab; k != (u32)-1)
    {
        auto* const R = ownership_records<NumWords>(s);
        const auto& f = R[k].free_bitmap;
        if constexpr (NumWords > 1)
            __builtin_prefetch(&f.words[(u32)std::countr_zero(f.summary)], 1);
        __builtin_prefetch(&R[k].owner, 1);
        if (const u32 next = R[k].next_owned_slab; next != (u32)-1)
            __builtin_prefetch(&R[next], 1);
    }
}

template<u32 NumWords>
void choose_current_slab(pool<thread_model::multi_threaded>& pool, owned_slab_state& o, u32 slab_owner_id)
{
    pool_state<thread_model::multi_threaded>& s = pool.s;
    auto* const R = ownership_records<NumWords>(s);
    u32 k = o.first_owned_slab;
    if (k != (u32)-1)
    {
        remove_from_owned_slab_list(R, o, k);
        if (has_records_exceeding_l2_cache<NumWords>(s)) [[unlikely]]
            prefetch_first_owned_slab<NumWords>(s, o);
        // Checked before collecting, since a slab emptied by remote deallocations isn't counted.
        if (o.num_kept_empty_slabs && is_slab_empty<NumWords>(pool.P, R[k].free_bitmap, k))
            o.num_kept_empty_slabs--;
        collect_flagged_remote_deallocations(R[k], slab_owner_id);
    }
    else
    {
        lock_pool(s);
        k = adopt_lowest_nonfull_slab<NumWords>(pool.P, s, slab_owner_id);
        o.num_slab_creations_at_last_return = s.num_slab_creations;
        o.num_slab_adoptions_at_last_return = s.num_slab_adoptions;
        unlock_pool(s);
    }
    o.num_slabs_chosen_since_last_return++;
    o.current_slab = k;
    o.current_slab_record = &R[k];
    o.first_buffer_address_of_current_slab = s.arena_base + (usize)R[k].first_buffer_offset * 16;
}

// Returns a buffer from the calling thread's slabs of pool, and puts up to (bin.capacity + 1) / 2 other buffers
// of the same slab in bin, which is empty.
template<u32 NumWords>
char* allocate_buffers_from_owned_slabs(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin)
{
    owned_slab_state& o = bin.owned_slabs;
    const u32 id = current_thread_cache.slab_owner_id;
    if (!o.current_slab_record)
        choose_current_slab<NumWords>(pool, o, id);
    auto& r = *static_cast<slab_ownership_record<NumWords>*>(o.current_slab_record);
    auto& f = r.free_bitmap;
    fm_debug3_assert(has_free_buffer(f) && bin.num_buffers == 0);
    const u32 buffer_bytes = pool.P.buffer_bytes, n = (bin.capacity + 1) / 2;
    // The bin is popped from its end, so buffers go in from index n down to go out in address order.
    u32 j = n + 1;
    do
    {
        u32 w = 0;
        if constexpr (NumWords > 1)
            w = (u32)std::countr_zero(f.summary);
        u64 word = f.words[w];
        do
        {
            const u32 i = w * 64 + (u32)std::countr_zero(word);
            bin.buffers[--j] = o.first_buffer_address_of_current_slab + (usize)i * buffer_bytes;
            word &= word - 1;
        }
        while (word && j);
        f.words[w] = word;
        if constexpr (NumWords > 1)
        {
            if (!word)
                f.summary &= f.summary - 1;
        }
    }
    while (j && has_free_buffer(f));
    const u32 num_taken = n + 1 - j;
    if constexpr (NumWords > 1)
        f.num_allocated_buffers += num_taken;
    add_to_net_allocated_buffers(o, num_taken);
    char* const p = static_cast<char*>(bin.buffers[n]);
    if (j) [[unlikely]]
        for (u32 k = 0; k + 1 < num_taken; k++)
            bin.buffers[k] = bin.buffers[j + k];
    bin.num_buffers = num_taken - 1;
    if (release_slab_if_full(r, id))
    {
        forget_slab_of_last_deallocation(o, &r);
        o.current_slab_record = nullptr;
        o.current_slab = (u32)-1;
    }
    return p;
}

// Gives slab, which a thread owns, to the pool. The caller holds the pool's lock.
template<u32 NumWords>
void return_owned_slab_while_pool_locked(pool<thread_model::multi_threaded>& pool, u32 slab)
{
    atomic_exchange(&ownership_records<NumWords>(pool.s)[slab].owner, owned_by_pool, memory_order::acq_rel);
    return_slab_while_pool_locked<NumWords>(pool.P, pool.s, slab);
}

// Gives every slab on o's list to the pool. The caller holds the pool's lock, and no other thread may use o
// meanwhile.
template<u32 NumWords>
void return_listed_slabs_while_pool_locked(pool<thread_model::multi_threaded>& pool, owned_slab_state& o)
{
    for (u32 k = o.first_owned_slab; k != (u32)-1; )
    {
        const u32 next = ownership_records<NumWords>(pool.s)[k].next_owned_slab;
        return_owned_slab_while_pool_locked<NumWords>(pool, k);
        k = next;
    }
    o.first_owned_slab = (u32)-1;
    o.slab_bytes_of_last_deallocation = 0;
    o.num_kept_empty_slabs = 0;
    o.num_listed_slabs = 0;
    o.num_slabs_chosen_since_last_return = 0;
}

// Returns true when other threads need the slabs on o's list. If a thread that mostly frees returned its slabs
// only after the pool ran out, the pool would gain a slab each time.
bool needs_listed_slab_return(const pool_state<thread_model::multi_threaded>& s, const owned_slab_state& o)
{
    constexpr u32 max_excess_slabs = 4;
    return atomic_load(&s.num_slab_creations, memory_order::relaxed) != o.num_slab_creations_at_last_return ||
           o.num_listed_slabs > o.num_slabs_chosen_since_last_return + max_excess_slabs &&
           atomic_load(&s.num_slab_adoptions, memory_order::relaxed) != o.num_slab_adoptions_at_last_return;
}

// Gives the calling thread's slabs except its current one to the pool, where other threads can allocate from them.
template<u32 NumWords>
[[fm_noinline]] void return_listed_slabs_to_pool(pool<thread_model::multi_threaded>& pool, owned_slab_state& o)
{
    o.num_slab_creations_at_last_return = atomic_load(&pool.s.num_slab_creations, memory_order::relaxed);
    o.num_slab_adoptions_at_last_return = atomic_load(&pool.s.num_slab_adoptions, memory_order::relaxed);
    if (o.first_owned_slab != (u32)-1)
    {
        lock_pool(pool.s);
        return_listed_slabs_while_pool_locked<NumWords>(pool, o);
        unlock_pool(pool.s);
    }
}

// The caller holds the pool's lock, and no other thread may use o meanwhile.
void return_owned_slabs_while_pool_locked(pool<thread_model::multi_threaded>& pool, owned_slab_state& o) noexcept
{
    call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 N = decltype(num_words)::value;
        return_listed_slabs_while_pool_locked<N>(pool, o);
        if (o.current_slab != (u32)-1)
            return_owned_slab_while_pool_locked<N>(pool, o.current_slab);
    });
    o.current_slab_record = nullptr;
    o.current_slab = (u32)-1;
}

void abandon_owned_slabs(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept
{
    owned_slab_state& o = bin.owned_slabs;
    lock_pool(pool.s);
    return_owned_slabs_while_pool_locked(pool, o);
    pool.s.num_allocated_buffers += o.net_allocated_buffers;
    // Unless the pool stays locked here, num_allocated_buffers_with_thread_owned_slabs() may count them twice.
    atomic_store(&o.net_allocated_buffers, 0u, memory_order::relaxed);
    unlock_pool(pool.s);
}

} // namespace

constinit thread_local thread_cache current_thread_cache;

thread_cache_bin* find_or_create_thread_cache_bin(pool<thread_model::multi_threaded>& pool) noexcept
{
    thread_cache& cache = current_thread_cache;
    pool_state<thread_model::multi_threaded>& s = pool.s;
    const u32 key = s.thread_cache_key;
    fm_debug3_assert(key != (u32)-1);
    if (key < cache.num_bins && cache.bins[key])
        return cache.bins[key];
    else if (cache.is_shutting_down)
        return nullptr;
    else
    {
        if (!cache.bins)
            [[maybe_unused]] static thread_local thread_cache_cleanup cleanup;
        auto* const bin = new (std::nothrow) thread_cache_bin{};
        if (!bin)
            fm_abort("can't allocate thread cache bin");
        bin->pool = &pool;
        bin->cache = &cache;
        bin->capacity = thread_cache_bin_capacity(pool.P.buffer_bytes);
        bin->owned_slabs = state_without_owned_slabs;
        bin->owned_slabs.num_slab_creations_at_last_return =
            atomic_load(&s.num_slab_creations, memory_order::relaxed);
        bin->owned_slabs.num_slab_adoptions_at_last_return =
            atomic_load(&s.num_slab_adoptions, memory_order::relaxed);

        thread_cache_bin** larger_bins = nullptr;
        u32 num_bins = key + 1;
        if (key >= cache.num_bins)
        {
            if (num_bins < cache.num_bins * 2)
                num_bins = cache.num_bins * 2;
            if (num_bins < 16)
                num_bins = 16;
            larger_bins = new (std::nothrow) thread_cache_bin*[num_bins]{};
            if (!larger_bins)
                fm_abort("can't allocate %u thread cache bins", num_bins);
        }

        thread_cache_bin** replaced_bins = nullptr;
        thread_cache_lock.lock();
        if (!cache.slab_owner_id)
        {
            fm_assert(next_slab_owner_id < has_remote_deallocations_bit);
            cache.slab_owner_id = next_slab_owner_id++;
        }
        if (larger_bins)
        {
            for (u32 i = 0; i < cache.num_bins; i++)
                larger_bins[i] = cache.bins[i];
            replaced_bins = cache.bins;
            cache.bins = larger_bins;
            cache.num_bins = num_bins;
        }
        bin->next_of_pool = s.first_thread_cache_bin;
        if (s.first_thread_cache_bin)
            s.first_thread_cache_bin->prev_of_pool = bin;
        s.first_thread_cache_bin = bin;
        cache.bins[key] = bin;
        thread_cache_lock.unlock();
        delete[] replaced_bins;
        return bin;
    }
}

void delete_thread_cache_bins(pool<thread_model::multi_threaded>& pool) noexcept
{
    thread_cache_bin* unlinked_bins = nullptr;
    thread_cache_lock.lock();
    for (thread_cache_bin* bin = pool.s.first_thread_cache_bin; bin; )
    {
        thread_cache_bin* const next = bin->next_of_pool;
        if (!bin->is_thread_exiting)
        {
            unlink_thread_cache_bin(*bin);
            bin->next_of_pool = unlinked_bins;
            unlinked_bins = bin;
        }
        bin = next;
    }
    thread_cache_lock.unlock();

    while (thread_cache_bin* const bin = unlinked_bins)
    {
        abandon_owned_slabs(pool, *bin);
        // bin may be another thread's, so its buffers are freed as by a thread without a bin.
        call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
            for (u32 i = 0; i < bin->num_buffers; i++)
                deallocate_buffer_with_thread_owned_slabs<decltype(num_words)::value>(pool, nullptr,
                                                                                      bin->buffers[i]);
        });
        unlinked_bins = bin->next_of_pool;
        delete bin;
    }

    // The bins left belong to exiting threads, which use the pool until they unlink them.
    for (bool has_bins = true; has_bins; )
    {
        const u32 key = bin_unlinked_by_exiting_thread.prepare_wait();
        thread_cache_lock.lock();
        has_bins = pool.s.first_thread_cache_bin != nullptr;
        thread_cache_lock.unlock();
        if (has_bins)
            bin_unlinked_by_exiting_thread.commit_wait(key);
        else
            bin_unlinked_by_exiting_thread.cancel_wait();
    }
}

[[fm_noinline]]
char* refill_thread_cache_bin(pool<thread_model::multi_threaded>& pool, thread_cache_bin* bin) noexcept
{
    if (!bin) [[unlikely]]
        bin = find_or_create_thread_cache_bin(pool);
    const pool_constants& P = pool.P;
    return call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 N = decltype(num_words)::value;
        if (bin)
            return allocate_buffers_from_owned_slabs<N>(pool, *bin);
        else
        {
            lock_pool(pool.s);
            char* const p = allocate_buffer<N>(P, pool.s, P.buffer_bytes);
            unlock_pool(pool.s);
            return p;
        }
    });
}

[[fm_noinline]]
void push_to_thread_cache_bin_slowpath(pool<thread_model::multi_threaded>& pool, void* p,
                                       thread_cache_bin* bin) noexcept
{
    if (!bin) [[unlikely]]
        bin = find_or_create_thread_cache_bin(pool);
    call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 N = decltype(num_words)::value;
        if (!bin || !bin->capacity)
            deallocate_buffer_with_thread_owned_slabs<N>(pool, bin, p);
        else
        {
            if (bin->num_buffers == bin->capacity)
            {
                const u32 num_freed = (bin->capacity + 1) / 2;
                free_first_buffers_of_thread_cache_bin<N>(pool, *bin, num_freed);
                for (u32 i = num_freed; i < bin->capacity; i++)
                    bin->buffers[i - num_freed] = bin->buffers[i];
                bin->num_buffers -= num_freed;
            }
            poison_memory_region(p, pool.P.buffer_bytes);
            bin->buffers[bin->num_buffers++] = p;
        }
        if (bin && needs_listed_slab_return(pool.s, bin->owned_slabs)) [[unlikely]]
            return_listed_slabs_to_pool<N>(pool, bin->owned_slabs);
    });
}

void free_buffers_of_thread_cache_bin(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept
{
    if (bin.num_buffers)
        call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
            free_first_buffers_of_thread_cache_bin<decltype(num_words)::value>(pool, bin, bin.num_buffers);
        });
    bin.num_buffers = 0;
}

void return_empty_owned_slabs_to_pool(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept
{
    call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 N = decltype(num_words)::value;
        owned_slab_state& o = bin.owned_slabs;
        auto* const R = ownership_records<N>(pool.s);
        const u32 id = current_thread_cache.slab_owner_id;
        for (u32 k = o.first_owned_slab; k != (u32)-1; )
        {
            const u32 next = R[k].next_owned_slab;
            collect_flagged_remote_deallocations(R[k], id);
            if (is_slab_empty<N>(pool.P, R[k].free_bitmap, k))
            {
                remove_from_owned_slab_list(R, o, k);
                return_owned_slab_to_pool<N>(pool, o, k);
            }
            k = next;
        }
        o.num_kept_empty_slabs = 0;
        if (const u32 k = o.current_slab; k != (u32)-1)
        {
            collect_flagged_remote_deallocations(R[k], id);
            if (is_slab_empty<N>(pool.P, R[k].free_bitmap, k))
            {
                o.current_slab_record = nullptr;
                o.current_slab = (u32)-1;
                return_owned_slab_to_pool<N>(pool, o, k);
            }
        }
    });
}

void return_owned_slabs_to_pool(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept
{
    owned_slab_state& o = bin.owned_slabs;
    if (o.current_slab != (u32)-1 || o.first_owned_slab != (u32)-1)
    {
        lock_pool(pool.s);
        return_owned_slabs_while_pool_locked(pool, o);
        unlock_pool(pool.s);
    }
}

u32 num_allocated_buffers_with_thread_owned_slabs(pool<thread_model::multi_threaded>& pool) noexcept
{
    lock_pool(pool.s);
    u32 ret = pool.s.num_allocated_buffers;
    thread_cache_lock.lock();
    for (const thread_cache_bin* bin = pool.s.first_thread_cache_bin; bin; bin = bin->next_of_pool)
        ret += atomic_load(&bin->owned_slabs.net_allocated_buffers, memory_order::relaxed);
    thread_cache_lock.unlock();
    unlock_pool(pool.s);
    return ret;
}

[[fm_always_inline]]
void poison_memory_region([[maybe_unused]] const void* p, [[maybe_unused]] usize bytes) noexcept
{
#if fm_ASAN
    __asan_poison_memory_region(p, bytes);
#endif
}

[[fm_always_inline]]
void unpoison_memory_region([[maybe_unused]] const void* p, [[maybe_unused]] usize bytes) noexcept
{
#if fm_ASAN
    __asan_unpoison_memory_region(p, bytes);
#endif
}

// TODO: yield or block in the kernel after spinning a while. With more runnable threads than cores,
// a preempted holder costs each waiter up to a time slice of spinning.
[[fm_always_inline]] void lock_pool(pool_state<thread_model::multi_threaded>& s) noexcept
{
    constexpr u32 max_cpu_relax_calls_per_load = 64;
    u32 is_locked = atomic_load(&s.is_locked, memory_order::relaxed);
    u32 num_cpu_relax_calls = 1;
    for (;;)
        if (is_locked)
        {
            for (u32 i = 0; i < num_cpu_relax_calls; i++)
                cpu_relax();
            if (num_cpu_relax_calls < max_cpu_relax_calls_per_load)
                num_cpu_relax_calls *= 2;
            is_locked = atomic_load(&s.is_locked, memory_order::relaxed);
        }
        else if (atomic_compare_exchange_weak(&s.is_locked, is_locked, 1u, memory_order::acquire))
            return;
}

bool try_lock_pool(pool_state<thread_model::multi_threaded>& s) noexcept
{
    u32 is_locked = atomic_load(&s.is_locked, memory_order::relaxed);
    while (!is_locked)
        if (atomic_compare_exchange_weak(&s.is_locked, is_locked, 1u, memory_order::acquire))
            return true;
    return false;
}

[[fm_always_inline]] void unlock_pool(pool_state<thread_model::multi_threaded>& s) noexcept
{
    const bool needs_decommit_check = s.needs_decommit_check;
    s.needs_decommit_check = 0;
    atomic_store(&s.is_locked, 0u, memory_order::release);
    if (needs_decommit_check) [[unlikely]]
        decommit_free_extents_if_due<thread_model::multi_threaded>(*s.arena);
}

// The caller set s.needs_empty_slab_check while it was clear, or took s off the arena's list with it still set.
template<thread_model ThreadModel>
void push_pool_needing_empty_slab_check(pool_state<ThreadModel>& s) noexcept
{
    u32* const first = &s.arena->first_pool_needing_empty_slab_check;
    u32 top = atomic_load(first, memory_order::relaxed);
    do
        s.next_pool_needing_empty_slab_check = top;
    while (!atomic_compare_exchange_weak(first, top, s.pool_pointer_index, memory_order::release));
}

template<thread_model ThreadModel>
void set_needs_empty_slab_check(pool_state<ThreadModel>& s) noexcept
{
    if (!s.needs_empty_slab_check)
    {
        s.needs_empty_slab_check = 1;
        push_pool_needing_empty_slab_check(s);
    }
}

template<u32 NumWords>
void free_cached_arrays(const pool_constants& P, pool_state<thread_model::single_threaded>& s) noexcept
{
    const auto deallocate_buffers = [&](void* const* buffers, u32 num_buffers) {
        for (u32 i = 0; i < num_buffers; i++)
            deallocate_buffer<NumWords>(P, s, buffers[i], P.buffer_bytes, P.buffer_index_multiplier,
                                        P.slab_bytes, P.num_buffers_per_slab, P.is_slab_of_last_deallocation_cached,
                                        P.is_empty_slab_given_back);
    };
    for (u32 i = 0; i < s.num_small_array_caches; i++)
    {
        small_array_cache& cache = s.small_array_caches[i];
        deallocate_buffers(cache.cached_buffers,
                           cache.next_freed_array_index % small_array_cache::num_cached_buffer_entries);
        cache.next_freed_array_index &= ~(small_array_cache::num_cached_buffer_entries - 1);
    }
    deallocate_buffers(s.cached_arrays, s.num_cached_arrays);
    s.num_cached_arrays = 0;
}

// Freed one at a time, each array waits for its pagemap entry and then for its slab's free bitmap.
template<u32 NumWords>
[[fm_noinline]] void prefetch_and_free_first_cached_arrays(const pool_constants& P,
                                                           pool_state<thread_model::single_threaded>& s,
                                                           void* p) noexcept
{
    constexpr u32 num_entries = small_array_cache::num_cached_buffer_entries;
    void** cached_arrays = nullptr;
    u32* next_freed_array_index = nullptr;
    u32 num_cached_arrays = 0;
    for (u32 i = 0; i < s.num_small_array_caches; i++)
    {
        small_array_cache& cache = s.small_array_caches[i];
        if (cache.next_freed_array_index % num_entries == small_array_cache::max_cached_buffers)
        {
            cached_arrays = cache.cached_buffers;
            next_freed_array_index = &cache.next_freed_array_index;
            num_cached_arrays = small_array_cache::max_cached_buffers;
            break;
        }
    }
    if (!num_cached_arrays && s.num_cached_arrays == s.max_cached_arrays)
    {
        cached_arrays = s.cached_arrays;
        next_freed_array_index = &s.num_cached_arrays;
        num_cached_arrays = s.num_cached_arrays;
    }
    // The pagemap entries and free bitmaps of slabs this close together mostly stay in the CPU's L2 cache.
    constexpr iptr max_near_bytes = 32 << 20;
    const iptr bytes_from_oldest = num_cached_arrays ? (iptr)((uptr)p - (uptr)cached_arrays[0]) : 0;
    if (bytes_from_oldest > max_near_bytes || bytes_from_oldest < -max_near_bytes)
    {
        const u32 num_freed_arrays = num_cached_arrays / 2;
        *next_freed_array_index -= num_freed_arrays;
        void* arrays[num_entries / 2 + 1];
        u32 slabs[num_entries / 2 + 1];
        fm_debug_assert(num_freed_arrays < std::size(arrays));
        std::memcpy(arrays, cached_arrays, num_freed_arrays * sizeof *arrays);
        arrays[num_freed_arrays] = p;
        std::memmove(cached_arrays, cached_arrays + num_freed_arrays,
                     (num_cached_arrays - num_freed_arrays) * sizeof *cached_arrays);

        auto* const F = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps);
        for (u32 j = 0; j <= num_freed_arrays; j++)
        {
            slabs[j] = find_buffer_slab(s, arrays[j]);
            __builtin_prefetch(&F[slabs[j]], 1);
        }
        for (u32 j = 0; j <= num_freed_arrays; j++)
        {
            auto& f = F[slabs[j]];
            const usize offset = (usize)((uptr)arrays[j] - (uptr)s.arena_base);
            const u64 offset_in_slab = (u64)offset - (u64)f.first_buffer_offset * 16;
            const u32 i = (u32)((offset_in_slab * P.buffer_index_multiplier) >> 32);
            // A wrong pointer can give any i. Freeing it aborts later.
            __builtin_prefetch(&f.words[i / 64 % NumWords], 1);
        }
        for (u32 j = 0; j < num_freed_arrays; j++)
            deallocate_buffer_outside_slab_of_last_deallocation<NumWords>(
                P, s, arrays[j], P.buffer_bytes, P.buffer_index_multiplier, P.slab_bytes, P.num_buffers_per_slab,
                false, P.is_empty_slab_given_back);
    }
}

void free_cached_arrays(pool<thread_model::single_threaded>& pool) noexcept
{
    if (pool.s.num_small_array_caches || pool.s.num_cached_arrays)
        call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
            free_cached_arrays<decltype(num_words)::value>(pool.P, pool.s);
        });
}

template<u32 NumWords>
void create_nonfull_slab(const pool_constants& P, pool_state<thread_model::single_threaded>& s)
{
    free_cached_arrays<NumWords>(P, s);
    if (!s.free_bitmap_of_lowest_nonfull_slab)
        create_slab<NumWords>(P, s);
}

template<u32 NumWords>
u32 find_or_create_nonfull_slab(const pool_constants& P, pool_state<thread_model::multi_threaded>& s)
{
    while (s.lowest_nonfull_slab == (u32)-1)
    {
        if (atomic_load(&s.is_slab_creation_in_progress, memory_order::relaxed))
        {
            unlock_pool(s);
            while (atomic_load(&s.is_slab_creation_in_progress, memory_order::relaxed))
                std::this_thread::yield();
            lock_pool(s);
        }
        else
            create_slab<NumWords>(P, s);
    }
    return s.lowest_nonfull_slab;
}


template<thread_model ThreadModel>
void add_to_nonfull_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab, u32 unit)
{
    if constexpr (ThreadModel == thread_model::single_threaded)
    {
        u64* const word = &s.nonfull_slab_bitmap[0][unit / 64];
        fm_debug3_assert(is_slab_bitmap_page_committed(s, word));
        const u64 old = *word;
        *word = old | u64{1} << (unit % 64);
        if (unit < s.lowest_nonfull_slab_unit)
            set_lowest_nonfull_slab(P, s, slab, unit);
        if (!old) [[unlikely]]
            set_bit_with_summaries(s, s.nonfull_slab_bitmap + 1, P.num_nonfull_slab_bitmap_levels - 1, unit / 64);
    }
    else
    {
        set_bit_with_summaries(s, s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels, unit);
        if (s.lowest_nonfull_slab == (u32)-1 || unit < s.lowest_nonfull_slab_unit)
            set_lowest_nonfull_slab(P, s, slab, unit);
    }
}

template<thread_model ThreadModel>
[[fm_noinline]]
void remove_from_nonfull_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 unit)
{
    if constexpr (ThreadModel == thread_model::single_threaded)
    {
        const u64 word = s.nonfull_slab_bitmap[0][unit / 64] & ~(u64{1} << (unit % 64));
        if (!word) [[unlikely]]
            remove_only_nonfull_slab_in_word(P, s, unit);
        else
        {
            s.nonfull_slab_bitmap[0][unit / 64] = word;
            if (unit == s.lowest_nonfull_slab_unit)
            {
                const u32 lowest = unit / 64 * 64 + (u32)std::countr_zero(word);
                set_lowest_nonfull_slab(P, s, slab_at_unit(s, lowest), lowest);
            }
        }
    }
    else
    {
        clear_bit_with_summaries(s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels, unit);
        if (unit == s.lowest_nonfull_slab_unit)
        {
            const u64 word = s.nonfull_slab_bitmap[0][unit / 64];
            const u32 lowest = word ? unit / 64 * 64 + (u32)std::countr_zero(word)
                                    : find_lowest_set_bit(s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels);
            if (lowest == (u32)-1)
                clear_lowest_nonfull_slab(s);
            else
                set_lowest_nonfull_slab(P, s, slab_at_unit(s, lowest), lowest);
        }
    }
}

template<thread_model ThreadModel>
[[fm_noinline]]
void add_to_emptied_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab)
{
    set_bit_with_summaries(s, s.emptied_slab_bitmap, P.num_given_back_slab_bitmap_levels, slab);
    add_to_emptied_slab_bytes(P, s, slab);
    set_needs_empty_slab_check(s);
}

template<u32 NumWords, thread_model ThreadModel>
void maybe_give_back_empty_slab(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab)
{
    auto* const F = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps);
    const u32 kept = s.kept_empty_slab;
    bool is_slab_kept = kept == (u32)-1 || kept == slab;
    if (!is_slab_kept && !is_slab_empty<NumWords>(P, F[kept], kept))
        is_slab_kept = true;
    if (is_slab_kept)
    {
        s.kept_empty_slab = slab;
        if (!(s.emptied_slab_bitmap[0][slab / 64] & u64{1} << (slab % 64)))
            add_to_emptied_slab_bitmap(P, s, slab);
    }
    else
        give_back_slab<NumWords>(P, s, slab);
}

template<thread_model ThreadModel>
void give_back_empty_slabs(const pool_constants& P, pool_state<ThreadModel>& s)
{
    u64* const* const levels = s.emptied_slab_bitmap;
    const u32 num_levels = P.num_given_back_slab_bitmap_levels;
    // create_slab() commits the top level's page, and a pool gets here only after creating a slab.
    fm_debug3_assert(is_slab_bitmap_page_committed(s, levels[num_levels - 1]));
    call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 NumWords = decltype(num_words)::value;
        const auto* const F = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps);
        for (u32 k; (k = find_lowest_set_bit(levels, num_levels)) != (u32)-1; )
        {
            clear_bit_with_summaries(levels, num_levels, k);
            subtract_from_emptied_slab_bytes(P, s, k);
            // give_back_slab() clears the emptied bit, so slab k hasn't gone back to the arena.
            fm_debug3_assert(F[k].first_buffer_offset != (u32)-1);
            if (is_slab_empty<NumWords>(P, F[k], k))
                give_back_slab<NumWords>(P, s, k);
            else if (s.kept_empty_slab == k)
            {
                // The single_threaded free fast path assumes the kept slab's emptied bit is set.
                s.kept_empty_slab = (u32)-1;
            }
        }
    });
}

template<thread_model ThreadModel>
pool<ThreadModel>::pool(const pool_constants& P) noexcept: P{P} {}

namespace {

// Gives s the lowest key that no live pool has. Called before other threads can find the pool, so that each one
// sees the key's entry in its thread_cache::bins as the key's last pool cleared it.
void assign_thread_cache_key(pool_state<thread_model::multi_threaded>& s)
{
    thread_cache_lock.lock();
    u32 key = 0;
    pool_state<thread_model::multi_threaded>** link = &first_pool_by_thread_cache_key;
    for (; *link && (*link)->thread_cache_key == key; key++)
        link = &(*link)->next_pool_by_thread_cache_key;
    s.thread_cache_key = key;
    s.next_pool_by_thread_cache_key = *link;
    *link = &s;
    thread_cache_lock.unlock();
}

void release_thread_cache_key(pool_state<thread_model::multi_threaded>& s)
{
    thread_cache_lock.lock();
    pool_state<thread_model::multi_threaded>** link = &first_pool_by_thread_cache_key;
    while (*link != &s)
        link = &(*link)->next_pool_by_thread_cache_key;
    *link = s.next_pool_by_thread_cache_key;
    thread_cache_lock.unlock();
}

} // namespace

template<thread_model ThreadModel>
pool<ThreadModel>* create_pool(const pool_constants& P, arena* arena)
{
    using pool_type = detail::pool<ThreadModel>;
    static_assert(sizeof(pool_type) <= pool_constants::pool_object_bytes);
    if (!arena)
    {
        auto* const pool = new (std::nothrow) pool_type{P};
        if (!pool) [[unlikely]]
            fm_abort("slab::memory_resource: operator new of a %zu-byte pool failed", sizeof(pool_type));
        return pool;
    }
    else
    {
        virtual_memory header_memory;
        header_memory.reserve(P.header_reservation_bytes);
        header_memory.commit(0, page_bytes);
        char* const base = header_memory.data();
        constexpr u32 pool_object_offset = pool_constants::header_page_offset;
        constexpr u32 pool_object_end = pool_object_offset + pool_constants::pool_object_bytes;
        auto* const pool = construct_at(reinterpret_cast<pool_type*>(base + pool_object_offset), P);
        pool_state<ThreadModel>& s = pool->s;
        s.arena = arena;
        s.arena_base = arena->base;
        s.pagemap = arena->pagemap;
        (void)start_lifetime_as_array<u64>(base + pool_object_end, (page_bytes - pool_object_end) / 8);
        for (u32 level = 0; level < P.num_nonfull_slab_bitmap_levels; level++)
            s.nonfull_slab_bitmap[level] = reinterpret_cast<u64*>(base) + P.nonfull_slab_bitmap_level_offset[level];
        for (u32 level = 0; level < P.num_given_back_slab_bitmap_levels; level++)
        {
            s.given_back_slab_bitmap[level] =
                reinterpret_cast<u64*>(base) + P.given_back_slab_bitmap_level_offset[level];
            s.emptied_slab_bitmap[level] = reinterpret_cast<u64*>(base) + P.emptied_slab_bitmap_level_offset[level];
        }
        s.committed_slab_bitmap_pages[0] = 1;
        s.free_bitmaps = base + P.free_bitmap_offset;
        if constexpr (ThreadModel == thread_model::multi_threaded)
        {
            s.ownership_records = base + P.ownership_record_offset;
            assign_thread_cache_key(s);
        }
        s.header_memory = move(header_memory);
        return pool;
    }
}

template<thread_model ThreadModel>
void destroy_pool(pool<ThreadModel>* pool) noexcept
{
    pool_state<ThreadModel>& s = pool->s;
    if constexpr (ThreadModel == thread_model::multi_threaded)
    {
        if (s.arena)
        {
            delete_thread_cache_bins(*pool);
            release_thread_cache_key(s);
        }
        fm_assert(atomic_load(&s.num_allocated_buffers, memory_order::relaxed) == 0);
    }
    else
    {
        free_cached_arrays(*pool);
        fm_assert(atomic_load(&s.num_allocations, memory_order::relaxed) == s.num_deallocations);
    }
    if (!s.arena)
        delete pool;
    else
    {
        virtual_memory header_memory = move(s.header_memory);
        destroy_at(pool);
    }
}

void* allocate_large_buffer(usize bytes, usize alignment) noexcept
{
    char* const p = virtual_memory::map_pages(bytes, alignment);
    poison_memory_region(p + bytes, round_up(bytes, virtual_memory::page_size()) - bytes);
#if fm_LSAN
    __lsan_register_root_region(p, bytes);
#endif
    return p;
}

void deallocate_large_buffer(void* p, usize bytes) noexcept
{
#if fm_LSAN
    __lsan_unregister_root_region(p, bytes);
#endif
    // ASan on Windows doesn't intercept VirtualFree, so the pages would stay poisoned after the release.
    unpoison_memory_region(p, round_up(bytes, virtual_memory::page_size()));
    virtual_memory::unmap_pages(static_cast<char*>(p), bytes);
}

#ifndef FM_NO_DEBUG3
namespace {

constexpr u32 num_address_bits = 48, num_table_level_bits = 15, num_last_table_level_bits = 14;
static_assert(num_address_bits == 2 * num_table_level_bits + num_last_table_level_bits + std::countr_zero(16u));

// Entry i points to the entries for the addresses from i << 33. Both levels below are kept until exit.
constinit void* allocation_record_table[1 << num_table_level_bits] = {};

template<typename T>
T* find_or_create_table_level(void** pointer, usize num_entries) noexcept
{
    void* level = atomic_load(pointer, memory_order::acquire);
    if (!level)
    {
        void* const new_level = std::calloc(num_entries, sizeof(T));
        if (!new_level)
            fm_abort("slab::memory_resource: calloc of %zu bytes failed", num_entries * sizeof(T));
        if (atomic_compare_exchange(pointer, level, new_level, memory_order::acq_rel))
            level = new_level;
        else
            std::free(new_level);
    }
    return static_cast<T*>(level);
}

// Returns null when no buffer can start at p.
allocation_record* find_allocation_record(const void* p) noexcept
{
    constexpr u32 num_entries = 1 << num_table_level_bits, num_last_entries = 1 << num_last_table_level_bits;
    const u64 i = (u64)(uptr)p / 16;
    if ((uptr)p % 16 != 0 || i >= u64{1} << (num_address_bits - 4))
        return nullptr;
    void** const level = find_or_create_table_level<void*>(
        &allocation_record_table[i >> (num_table_level_bits + num_last_table_level_bits)], num_entries);
    auto* const last_level = find_or_create_table_level<allocation_record>(
        &level[(i >> num_last_table_level_bits) % num_entries], num_last_entries);
    return &last_level[i % num_last_entries];
}

// found.owner is null when no buffer is allocated at p.
void check_deallocation(const void* p, const allocation_record& found, const allocation_record& record) noexcept
{
    if (!found.owner)
        fm_abort("slab::memory_resource: no buffer is allocated at %p", p);
    else if (found.owner != record.owner)
        fm_abort("slab::memory_resource: the buffer at %p is from another pool or memory_resource", p);
    else if (found.bytes != record.bytes || found.alignment_shift != record.alignment_shift)
        fm_abort("slab::memory_resource: the buffer at %p has %zu bytes aligned to %zu, deallocated as %zu aligned "
                 "to %zu", p, (usize)found.bytes, usize{1} << found.alignment_shift, (usize)record.bytes,
                 usize{1} << record.alignment_shift);
}

} // namespace

void add_allocation_record(const void* p, const allocation_record& record) noexcept
{
    allocation_record* const entry = find_allocation_record(p);
    fm_assert(entry && record.owner);
    if (atomic_exchange(&entry->owner, record.owner, memory_order::acquire))
        fm_abort("slab::memory_resource: the buffer at %p was allocated twice", p);
    entry->bytes = record.bytes;
    entry->alignment_shift = record.alignment_shift;
}

void remove_allocation_record(const void* p, const allocation_record& record) noexcept
{
    allocation_record found{};
    if (allocation_record* const entry = find_allocation_record(p))
    {
        // Read before the exchange, since another thread may write them once it allocates p again.
        found.bytes = entry->bytes;
        found.alignment_shift = entry->alignment_shift;
        found.owner = atomic_exchange(&entry->owner, nullptr, memory_order::release);
    }
    check_deallocation(p, found, record);
}

void check_allocation_record(const void* p, const allocation_record& record) noexcept
{
    allocation_record found{};
    if (allocation_record* const entry = find_allocation_record(p))
    {
        found.bytes = entry->bytes;
        found.alignment_shift = entry->alignment_shift;
        found.owner = atomic_load(&entry->owner, memory_order::relaxed);
    }
    check_deallocation(p, found, record);
}

thread_collision_check::thread_collision_check(u64& calling_thread_id) noexcept:
    _calling_thread_id{calling_thread_id}
{
    u64 expected = 0;
    const u64 id = curthread_id();
    if (atomic_compare_exchange(&_calling_thread_id, expected, id, memory_order::relaxed))
        _is_nested = false;
    else if (expected == id)
        _is_nested = true;
    else
        fm_abort("slab::memory_resource: two threads inside it at once, which its thread_model forbids");
}

thread_collision_check::~thread_collision_check() noexcept
{
    if (!_is_nested)
        atomic_store(&_calling_thread_id, u64{0}, memory_order::relaxed);
}
#endif

u32 find_or_assign_pool_per_type_index(u32& index, StringView type_name) noexcept
{
    const u32 i = atomic_load(&index, memory_order::relaxed);
    if (i != (u32)-1)
        return i;
    else
    {
        pool_per_type_index_lock.lock();
        u32 ret = atomic_load(&index, memory_order::relaxed);
        if (ret == (u32)-1)
        {
            if (num_pool_per_type_indexes == max_pool_per_type_indexes) [[unlikely]]
                fm_abort("slab::memory_resource: all %u pool per type indexes taken, none left for %.*s",
                         max_pool_per_type_indexes, (int)type_name.size(), type_name.data());
            ret = num_pool_per_type_indexes++;
            atomic_store(&index, ret, memory_order::relaxed);
        }
        pool_per_type_index_lock.unlock();
        return ret;
    }
}

template void prefetch_and_free_first_cached_arrays<1>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void prefetch_and_free_first_cached_arrays<2>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void prefetch_and_free_first_cached_arrays<4>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void prefetch_and_free_first_cached_arrays<8>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void prefetch_and_free_first_cached_arrays<16>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void prefetch_and_free_first_cached_arrays<32>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void prefetch_and_free_first_cached_arrays<64>(const pool_constants&,
    pool_state<thread_model::single_threaded>&, void*) noexcept;
template void create_nonfull_slab<1>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void create_nonfull_slab<2>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void create_nonfull_slab<4>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void create_nonfull_slab<8>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void create_nonfull_slab<16>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void create_nonfull_slab<32>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void create_nonfull_slab<64>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<1>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template u32 find_or_create_nonfull_slab<2>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template u32 find_or_create_nonfull_slab<4>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template u32 find_or_create_nonfull_slab<8>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template u32 find_or_create_nonfull_slab<16>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template u32 find_or_create_nonfull_slab<32>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template u32 find_or_create_nonfull_slab<64>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void maybe_give_back_empty_slab<1>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                            u32);
template void maybe_give_back_empty_slab<2>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                            u32);
template void maybe_give_back_empty_slab<4>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                            u32);
template void maybe_give_back_empty_slab<8>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                            u32);
template void maybe_give_back_empty_slab<16>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                             u32);
template void maybe_give_back_empty_slab<32>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                             u32);
template void maybe_give_back_empty_slab<64>(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                             u32);
template void maybe_give_back_empty_slab<1>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32);
template void maybe_give_back_empty_slab<2>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32);
template void maybe_give_back_empty_slab<4>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32);
template void maybe_give_back_empty_slab<8>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32);
template void maybe_give_back_empty_slab<16>(const pool_constants&, pool_state<thread_model::multi_threaded>&,
                                             u32);
template void maybe_give_back_empty_slab<32>(const pool_constants&, pool_state<thread_model::multi_threaded>&,
                                             u32);
template void maybe_give_back_empty_slab<64>(const pool_constants&, pool_state<thread_model::multi_threaded>&,
                                             u32);
template struct pool<thread_model::single_threaded>;
template pool<thread_model::single_threaded>* create_pool<thread_model::single_threaded>(const pool_constants&,
                                                                                         arena*);
template void destroy_pool(pool<thread_model::single_threaded>*) noexcept;
template void give_back_empty_slabs(const pool_constants&, pool_state<thread_model::single_threaded>&);
template void add_to_nonfull_slab_bitmap(const pool_constants&, pool_state<thread_model::single_threaded>&, u32,
                                         u32);
template void remove_from_nonfull_slab_bitmap(const pool_constants&, pool_state<thread_model::single_threaded>&,
                                              u32);
template void add_to_emptied_slab_bitmap(const pool_constants&, pool_state<thread_model::single_threaded>&, u32);
template void push_pool_needing_empty_slab_check(pool_state<thread_model::single_threaded>&) noexcept;
template void set_needs_empty_slab_check(pool_state<thread_model::single_threaded>&) noexcept;
template struct pool<thread_model::multi_threaded>;
template pool<thread_model::multi_threaded>* create_pool<thread_model::multi_threaded>(const pool_constants&,
                                                                                       arena*);
template void destroy_pool(pool<thread_model::multi_threaded>*) noexcept;
template void give_back_empty_slabs(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void add_to_nonfull_slab_bitmap(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                         u32);
template void remove_from_nonfull_slab_bitmap(const pool_constants&, pool_state<thread_model::multi_threaded>&,
                                              u32);
template void add_to_emptied_slab_bitmap(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32);
template void push_pool_needing_empty_slab_check(pool_state<thread_model::multi_threaded>&) noexcept;
template void set_needs_empty_slab_check(pool_state<thread_model::multi_threaded>&) noexcept;

} // namespace floormat::slab::detail
