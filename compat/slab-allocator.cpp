#include "slab-allocator.inl"
#include "start-lifetime-as.hpp"
#include "thread-id.hpp"
#include "virtual-memory.hpp"
#include <bit>
#include <new>
#include <utility>

namespace floormat::slab::detail {

namespace {

constexpr u32 page_bytes = pool_constants::page_bytes;

constinit u32 num_pool_per_type_indexes = 0;
constinit Spinlock pool_per_type_index_lock;

// Guards thread_cache_bin::pool, the bin lists of pools and num_thread_cache_keys.
constinit Spinlock thread_cache_lock;
constinit u32 num_thread_cache_keys = 0;

template<u32 NumWords>
void free_thread_cache_buffers(pool<thread_model::multi_threaded>& pool, void* const* buffers,
                               u32 num_buffers) noexcept;

void free_buffers_of_thread_cache_bin(pool<thread_model::multi_threaded>& pool, thread_cache_bin& bin) noexcept
{
    if (bin.num_buffers)
        call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
            free_thread_cache_buffers<decltype(num_words)::value>(pool, bin.buffers, bin.num_buffers);
        });
    bin.num_buffers = 0;
}

// Frees the calling thread's cached buffers and its bins when the thread exits.
struct thread_cache_cleanup
{
    ~thread_cache_cleanup() noexcept;
};

thread_cache_cleanup::~thread_cache_cleanup() noexcept
{
    thread_cache& cache = current_thread_cache;
    thread_cache_lock.lock();
    for (thread_cache_bin* bin = cache.first_bin; bin; )
    {
        if (auto* const pool = bin->pool)
        {
            free_buffers_of_thread_cache_bin(*pool, *bin);
            if (bin->prev_of_pool)
                bin->prev_of_pool->next_of_pool = bin->next_of_pool;
            else
                pool->s.first_thread_cache_bin = bin->next_of_pool;
            if (bin->next_of_pool)
                bin->next_of_pool->prev_of_pool = bin->prev_of_pool;
        }
        thread_cache_bin* const next = bin->next_of_thread;
        delete bin;
        bin = next;
    }
    thread_cache_lock.unlock();
    delete[] cache.bins;
    cache = {};
    cache.is_shutting_down = true;
}

usize round_up(usize x, usize multiple) { return (x + multiple - 1) / multiple * multiple; }

u64 mask_trailing_ones(u32 n) { return n ? ~u64{0} >> (64 - n) : 0; }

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
        atomic_store(&s.kept_empty_slab, (u32)-1, memory_order::relaxed);
    if constexpr (ThreadModel == thread_model::multi_threaded)
    {
        s.needs_decommit_check = 1;
        auto* const D = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps);
        D[slab].first_buffer_offset = (u32)-1;
    }
    else if (s.slab_of_last_deallocation == slab)
        s.slab_bytes_of_last_deallocation = 0;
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
        unlock_pool(P, s);
    }
    if (all_slab_indexes_in_use)
    {
        commit_pages_holding_bitmap(s, P.free_bitmap_offset, P.free_bitmap_bytes, k);
        if constexpr (is_multi_threaded)
            commit_pages_holding_bitmap(s, P.deallocation_bitmap_offset, P.deallocation_bitmap_bytes, k);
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
        auto* const D = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps);
        fm_debug3_assert(P.deallocation_bitmap_bytes == sizeof(*D));
        if (all_slab_indexes_in_use)
        {
            construct_at(D + k);
            atomic_store(&s.num_slabs_created, k + 1, memory_order::relaxed);
        }
        else
        {
            // A reused index keeps both counts, needs_merge and next_slab_to_merge, since a deallocate() into the
            // slab before it went back may not have counted or pushed it yet.
            for (u32 w = 0; w < NumWords; w++)
                fm_debug3_assert(!atomic_load(&D[k].words[w], memory_order::relaxed));
        }
        D[k].first_buffer_offset = first;
        f->num_allocations = D[k].num_allocations;
    }
    else if (all_slab_indexes_in_use)
        s.num_slabs_created = k + 1;
    add_to_nonfull_slab_bitmap(P, s, k, nonfull_slab_bitmap_index(first));
    if (!all_slab_indexes_in_use)
        s.num_given_back_slabs--;
    if constexpr (is_multi_threaded)
    {
        // Takes back buffers freed while the pool was unlocked, which come before slab k when in lower slabs.
        merge_deallocated_bits<NumWords>(P, s);
        atomic_store(&s.is_slab_creation_in_progress, 0u, memory_order::release);
    }
    if (s.lowest_nonfull_slab != k && f->first_buffer_offset != (u32)-1 && is_slab_empty(P, *f, k))
    {
        if (P.is_empty_slab_given_back)
            maybe_give_back_empty_slab<NumWords>(P, s, k);
        else
            add_to_emptied_slab_bitmap(P, s, k);
    }
}

// Retries are bounded by the buffers allocated when the caller took the lock, since allocate() waits for it.
[[fm_noinline]]
void unlock_pool_slowpath(const pool_constants& P, pool_state<thread_model::multi_threaded>& s, u32 word) noexcept
{
    bool needs_decommit_check = false;
    call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) {
        do
        {
            if (word & slab_emptied_while_locked_bit)
            {
                merge_deallocated_bits<decltype(num_words)::value>(P, s);
                word = pool_lock_bit | no_slab_to_merge;
            }
            needs_decommit_check = needs_decommit_check || s.needs_decommit_check;
            s.needs_decommit_check = 0;
        }
        while (!atomic_compare_exchange(&s.lock_and_first_slab_to_merge, word, word & no_slab_to_merge,
                                        memory_order::release));
    });
    if (needs_decommit_check)
        decommit_free_extents_if_due<thread_model::multi_threaded>(*s.arena);
}

// Frees p as a merge of its deallocation bit would, for a caller holding the lock of a pool with a thread cache.
// Such a pool takes no lock-free deallocate(), so its deallocation counts need no update.
template<u32 NumWords>
void deallocate_buffer_while_pool_locked(const pool_constants& P, pool_state<thread_model::multi_threaded>& s,
                                         void* p) noexcept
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
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[k];
    const u64 offset_in_slab = (u64)offset - (u64)f.first_buffer_offset * 16;
    fm_assert(offset_in_slab < (k ? P.slab_bytes : P.first_slab_bytes));
    const u32 i = (u32)((offset_in_slab * P.buffer_index_multiplier) >> 32);
    fm_assert(i * P.buffer_bytes == offset_in_slab);
    const u32 w = i / 64;
    const u64 mask = u64{1} << (i % 64);

    poison_memory_region(p, P.buffer_bytes);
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
    if (!had_free_buffer)
        add_to_nonfull_slab_bitmap(P, s, k, nonfull_slab_bitmap_index(f.first_buffer_offset));
    s.num_allocated_buffers--;
    if (is_slab_empty<NumWords>(P, f, k))
    {
        if (P.is_empty_slab_given_back)
            maybe_give_back_empty_slab<NumWords>(P, s, k);
        else if (!(s.emptied_slab_bitmap[0][k / 64] & u64{1} << (k % 64)))
            add_to_emptied_slab_bitmap(P, s, k);
    }
}

template<u32 NumWords>
void free_thread_cache_buffers(pool<thread_model::multi_threaded>& pool, void* const* buffers,
                               u32 num_buffers) noexcept
{
    lock_pool(pool.s);
    for (u32 i = 0; i < num_buffers; i++)
        deallocate_buffer_while_pool_locked<NumWords>(pool.P, pool.s, buffers[i]);
    unlock_pool(pool.P, pool.s);
}

} // namespace

constinit thread_local thread_cache current_thread_cache;

thread_cache_bin* find_or_create_thread_cache_bin(pool<thread_model::multi_threaded>& pool) noexcept
{
    thread_cache& cache = current_thread_cache;
    pool_state<thread_model::multi_threaded>& s = pool.s;
    u32 key = atomic_load(&s.thread_cache_key, memory_order::relaxed);
    if (key < cache.num_bins && cache.bins[key])
        return cache.bins[key];
    else if (cache.is_shutting_down)
        return nullptr;
    else
    {
        if (!cache.first_bin)
            [[maybe_unused]] static thread_local thread_cache_cleanup cleanup;
        thread_cache_lock.lock();
        key = s.thread_cache_key;
        if (key == (u32)-1)
        {
            fm_assert(num_thread_cache_keys < (u32)-1);
            key = num_thread_cache_keys++;
            atomic_store(&s.thread_cache_key, key, memory_order::relaxed);
        }
        thread_cache_lock.unlock();

        if (key >= cache.num_bins)
        {
            u32 num_bins = key + 1;
            if (num_bins < cache.num_bins * 2)
                num_bins = cache.num_bins * 2;
            if (num_bins < 16)
                num_bins = 16;
            auto** const bins = new (std::nothrow) thread_cache_bin*[num_bins]{};
            if (!bins)
                fm_abort("can't allocate %u thread cache bins", num_bins);
            for (u32 i = 0; i < cache.num_bins; i++)
                bins[i] = cache.bins[i];
            delete[] cache.bins;
            cache.bins = bins;
            cache.num_bins = num_bins;
        }

        auto* const bin = new (std::nothrow) thread_cache_bin{};
        if (!bin)
            fm_abort("can't allocate thread cache bin");
        bin->capacity = thread_cache_bin_capacity(pool.P.buffer_bytes);
        bin->next_of_thread = cache.first_bin;
        cache.first_bin = bin;
        thread_cache_lock.lock();
        bin->pool = &pool;
        bin->next_of_pool = s.first_thread_cache_bin;
        if (s.first_thread_cache_bin)
            s.first_thread_cache_bin->prev_of_pool = bin;
        s.first_thread_cache_bin = bin;
        thread_cache_lock.unlock();
        cache.bins[key] = bin;
        return bin;
    }
}

char* refill_thread_cache_bin(pool<thread_model::multi_threaded>& pool) noexcept
{
    thread_cache_bin* const bin = find_or_create_thread_cache_bin(pool);
    const pool_constants& P = pool.P;
    return call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 N = decltype(num_words)::value;
        lock_pool(pool.s);
        char* const p = allocate_buffer<N>(P, pool.s, P.buffer_bytes);
        if (bin)
        {
            fm_debug3_assert(bin->num_buffers == 0);
            const u32 num_buffers = bin->capacity / 2;
            // The bin is popped from its end, so its buffers go out in the order allocate_buffer() returned them.
            for (u32 i = num_buffers; i > 0; i--)
                bin->buffers[i - 1] = allocate_buffer<N>(P, pool.s, P.buffer_bytes);
            bin->num_buffers = num_buffers;
        }
        unlock_pool(P, pool.s);
        return p;
    });
}

void push_to_thread_cache_bin_slowpath(pool<thread_model::multi_threaded>& pool, void* p) noexcept
{
    thread_cache_bin* const bin = find_or_create_thread_cache_bin(pool);
    call_with_num_bitmap_words(pool.P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 N = decltype(num_words)::value;
        if (!bin || !bin->capacity)
            free_thread_cache_buffers<N>(pool, &p, 1);
        else
        {
            if (bin->num_buffers == bin->capacity)
            {
                const u32 num_freed = bin->capacity / 2;
                free_thread_cache_buffers<N>(pool, bin->buffers, num_freed);
                for (u32 i = num_freed; i < bin->capacity; i++)
                    bin->buffers[i - num_freed] = bin->buffers[i];
                bin->num_buffers -= num_freed;
            }
            poison_memory_region(p, pool.P.buffer_bytes);
            bin->buffers[bin->num_buffers++] = p;
        }
    });
}

void free_buffers_of_thread_cache_bins(pool<thread_model::multi_threaded>& pool) noexcept
{
    thread_cache_lock.lock();
    for (thread_cache_bin* bin = pool.s.first_thread_cache_bin; bin; bin = bin->next_of_pool)
    {
        free_buffers_of_thread_cache_bin(pool, *bin);
        bin->pool = nullptr;
        bin->prev_of_pool = nullptr;
    }
    pool.s.first_thread_cache_bin = nullptr;
    thread_cache_lock.unlock();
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
    u32 word = atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed);
    u32 num_cpu_relax_calls = 1;
    for (;;)
        if (word & pool_lock_bit)
        {
            for (u32 i = 0; i < num_cpu_relax_calls; i++)
                cpu_relax();
            if (num_cpu_relax_calls < max_cpu_relax_calls_per_load)
                num_cpu_relax_calls *= 2;
            word = atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed);
        }
        else if (atomic_compare_exchange_weak(&s.lock_and_first_slab_to_merge, word, word | pool_lock_bit,
                                              memory_order::acquire))
            return;
}

bool try_lock_pool(pool_state<thread_model::multi_threaded>& s) noexcept
{
    u32 word = atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed);
    while (!(word & pool_lock_bit))
        if (atomic_compare_exchange_weak(&s.lock_and_first_slab_to_merge, word, word | pool_lock_bit,
                                         memory_order::acquire))
            return true;
    return false;
}

[[fm_always_inline]]
void unlock_pool(const pool_constants& P, pool_state<thread_model::multi_threaded>& s) noexcept
{
    u32 word = atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed);
    if ((word & slab_emptied_while_locked_bit) || s.needs_decommit_check ||
        !atomic_compare_exchange(&s.lock_and_first_slab_to_merge, word, word & no_slab_to_merge,
                                 memory_order::release)) [[unlikely]]
        unlock_pool_slowpath(P, s, word);
}

template<u32 NumWords>
void merge_deallocated_bits_of_every_slab(const pool_constants& P, pool_state<thread_model::multi_threaded>& s);

template<u32 NumWords>
[[fm_noinline]] void push_slab_to_merge(const pool_constants& P, pool_state<thread_model::multi_threaded>& s,
                                        u32 slab, bool is_slab_emptied) noexcept
{
    auto& d = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps)[slab];
    atomic_fetch_add(&s.num_slab_pushes_in_progress, 1u, memory_order::relaxed);
    // When needs_merge was set, the merge that next clears it takes the caller's bit, if none took it earlier.
    const bool is_slab_on_list = atomic_exchange(&d.needs_merge, u8{1}, memory_order::acq_rel);
    if (!is_slab_on_list || is_slab_emptied)
    {
        u32 word = atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed), new_word;
        do
        {
            new_word = word;
            if (!is_slab_on_list)
            {
                d.next_slab_to_merge = word & no_slab_to_merge;
                new_word = (word & ~no_slab_to_merge) | slab;
            }
            if (is_slab_emptied)
                new_word |= word & pool_lock_bit ? slab_emptied_while_locked_bit : pool_lock_bit;
        }
        while (!atomic_compare_exchange_weak(&s.lock_and_first_slab_to_merge, word, new_word,
                                             memory_order::acq_rel));
        atomic_fetch_sub(&s.num_slab_pushes_in_progress, 1u, memory_order::release);
        if (is_slab_emptied && !(word & pool_lock_bit))
        {
            // Another push may have set needs_merge without putting the slab on the list yet.
            const bool is_slab_push_in_progress =
                is_slab_on_list && atomic_load(&s.num_slab_pushes_in_progress, memory_order::acquire);
            merge_deallocated_bits<NumWords>(P, s);
            if (is_slab_push_in_progress)
                merge_deallocated_bits_of_every_slab<NumWords>(P, s);
            unlock_pool(P, s);
        }
    }
    else
        atomic_fetch_sub(&s.num_slab_pushes_in_progress, 1u, memory_order::release);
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

// The slab must not have gone back to the arena.
template<u32 NumWords>
void merge_deallocated_bits_of_slab(const pool_constants& P, pool_state<thread_model::multi_threaded>& s, u32 slab)
{
    auto& f = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps)[slab];
    auto& d = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps)[slab];
    u32 num_bits = 0;
    bool had_free_buffer;
    if constexpr (NumWords > 1)
    {
        had_free_buffer = f.summary != 0;
        u64 summary = atomic_exchange(&d.summary, u64{0}, memory_order::acq_rel);
        while (summary)
        {
            const u32 w = (u32)std::countr_zero(summary);
            summary &= summary - 1;
            const u64 bits = atomic_exchange(&d.words[w], u64{0}, memory_order::acq_rel);
            fm_assert(!(f.words[w] & bits));
            if (bits)
            {
                f.words[w] |= bits;
                f.summary |= u64{1} << w;
                num_bits += (u32)std::popcount(bits);
            }
        }
    }
    else
    {
        had_free_buffer = f.words[0] != 0;
        const u64 bits = atomic_exchange(&d.words[0], u64{0}, memory_order::acq_rel);
        fm_assert(!(f.words[0] & bits));
        f.words[0] |= bits;
        num_bits = (u32)std::popcount(bits);
    }
    s.num_allocated_buffers -= num_bits;
    if constexpr (NumWords > 1)
        f.num_allocated_buffers -= num_bits;
    if (!had_free_buffer && num_bits)
        add_to_nonfull_slab_bitmap(P, s, slab, nonfull_slab_bitmap_index(f.first_buffer_offset));
    if (num_bits && is_slab_empty<NumWords>(P, f, slab))
    {
        if (P.is_empty_slab_given_back)
            maybe_give_back_empty_slab<NumWords>(P, s, slab);
        else if (!(s.emptied_slab_bitmap[0][slab / 64] & u64{1} << (slab % 64)))
            add_to_emptied_slab_bitmap(P, s, slab);
    }
}

// Merges the bits of every deallocate() that happened before the call, whether or not its slab is listed.
// Costs one load per created slab.
template<u32 NumWords>
void merge_deallocated_bits_of_every_slab(const pool_constants& P, pool_state<thread_model::multi_threaded>& s)
{
    const auto* const F = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps);
    const auto* const D = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps);
    const u32 num_slabs = atomic_load(&s.num_slabs_created, memory_order::relaxed);
    for (u32 k = 0; k < num_slabs; k++)
    {
        bool has_deallocated_bits;
        if constexpr (NumWords > 1)
            has_deallocated_bits = atomic_load(&D[k].summary, memory_order::relaxed) != 0;
        else
            has_deallocated_bits = atomic_load(&D[k].words[0], memory_order::relaxed) != 0;
        if (F[k].first_buffer_offset != (u32)-1 && has_deallocated_bits)
            merge_deallocated_bits_of_slab<NumWords>(P, s, k);
    }
}

template<u32 NumWords, thread_model ThreadModel>
u32 find_or_create_nonfull_slab(const pool_constants& P, pool_state<ThreadModel>& s)
{
    while (s.lowest_nonfull_slab == (u32)-1)
    {
        if constexpr (ThreadModel == thread_model::multi_threaded)
        {
            // Loaded before the merge, since a push that ends after it can list a slab the merge missed.
            const bool is_slab_push_in_progress = atomic_load(&s.num_slab_pushes_in_progress, memory_order::acquire);
            merge_deallocated_bits<NumWords>(P, s);
            if (s.lowest_nonfull_slab == (u32)-1 && is_slab_push_in_progress)
                merge_deallocated_bits_of_every_slab<NumWords>(P, s);
            if (s.lowest_nonfull_slab != (u32)-1)
                break;
            else if (atomic_load(&s.is_slab_creation_in_progress, memory_order::relaxed))
            {
                unlock_pool(P, s);
                while (atomic_load(&s.is_slab_creation_in_progress, memory_order::relaxed))
                    std::this_thread::yield();
                lock_pool(s);
            }
            else
                create_slab<NumWords>(P, s);
        }
        else
            create_slab<NumWords>(P, s);
    }
    return s.lowest_nonfull_slab;
}

template<u32 NumWords>
void merge_deallocated_bits(const pool_constants& P, pool_state<thread_model::multi_threaded>& s)
{
    constexpr u32 locked_with_empty_list = pool_lock_bit | no_slab_to_merge;
    auto* const F = static_cast<slab_free_bitmap<NumWords>*>(s.free_bitmaps);
    auto* const D = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps);
    while (atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed) != locked_with_empty_list)
    {
        u32 k = atomic_exchange(&s.lock_and_first_slab_to_merge, locked_with_empty_list, memory_order::acquire);
        fm_debug3_assert(k & pool_lock_bit);
        // The deallocate() that set the bit may have emptied a slab another push hasn't put on the list yet.
        // At count 0 that push has put it there, and the next exchange takes it.
        const bool is_slab_emptied_while_locked = k & slab_emptied_while_locked_bit;
        const bool is_slab_push_in_progress =
            is_slab_emptied_while_locked && atomic_load(&s.num_slab_pushes_in_progress, memory_order::acquire);
        k &= no_slab_to_merge;
        while (k != no_slab_to_merge)
        {
            auto& d = D[k];
            // Read before the flag clears, since a deallocate() that then finds it clear pushes the slab again.
            const u32 next = d.next_slab_to_merge;
            // Cleared before the bits are taken, so a deallocate() setting a bit after that pushes the slab again.
            (void)atomic_exchange(&d.needs_merge, u8{0}, memory_order::acq_rel);
            if (F[k].first_buffer_offset == (u32)-1)
            {
                // Pushed by a deallocate() that freed into the slab before it went back to the arena.
                for (u32 w = 0; w < NumWords; w++)
                    fm_debug3_assert(!atomic_load(&d.words[w], memory_order::relaxed));
            }
            else
                merge_deallocated_bits_of_slab<NumWords>(P, s, k);
            k = next;
        }
        if (is_slab_push_in_progress)
        {
            merge_deallocated_bits_of_every_slab<NumWords>(P, s);
            break;
        }
        else if (!is_slab_emptied_while_locked)
            break;
    }
}

template<thread_model ThreadModel>
[[fm_noinline]]
void add_to_nonfull_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 slab, u32 unit)
{
    set_bit_with_summaries(s, s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels, unit);
    if (s.lowest_nonfull_slab == (u32)-1 || unit < s.lowest_nonfull_slab_unit)
    {
        s.lowest_nonfull_slab = slab;
        s.lowest_nonfull_slab_unit = unit;
    }
}

template<thread_model ThreadModel>
[[fm_noinline]]
void remove_from_nonfull_slab_bitmap(const pool_constants& P, pool_state<ThreadModel>& s, u32 unit)
{
    clear_bit_with_summaries(s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels, unit);
    if (unit == s.lowest_nonfull_slab_unit)
    {
        const u64 word = s.nonfull_slab_bitmap[0][unit / 64];
        const u32 lowest = word ? unit / 64 * 64 + (u32)std::countr_zero(word)
                                : find_lowest_set_bit(s.nonfull_slab_bitmap, P.num_nonfull_slab_bitmap_levels);
        if (lowest == (u32)-1)
            s.lowest_nonfull_slab = (u32)-1;
        else
        {
            u32 entry;
            if constexpr (ThreadModel == thread_model::multi_threaded)
                entry = atomic_load(&s.pagemap[lowest], memory_order::relaxed);
            else
                entry = s.pagemap[lowest];
            s.lowest_nonfull_slab = entry >> arena::num_extent_start_bits;
            s.lowest_nonfull_slab_unit = lowest;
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
    {
        is_slab_kept = true;
        if constexpr (ThreadModel == thread_model::multi_threaded)
        {
            // Either the deallocate() that empties kept loads slab here and merges, or this load sees its count.
            atomic_store(&s.kept_empty_slab, slab, memory_order::seq_cst);
            const auto* const D = static_cast<slab_deallocation_bitmap<NumWords>*>(s.deallocation_bitmaps);
            if (atomic_load(&D[kept].num_deallocations, memory_order::seq_cst) == D[kept].num_allocations)
            {
                atomic_store(&s.kept_empty_slab, kept, memory_order::relaxed);
                is_slab_kept = false;
            }
        }
    }
    if (is_slab_kept)
    {
        atomic_store(&s.kept_empty_slab, slab, memory_order::relaxed);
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
            else if constexpr (ThreadModel == thread_model::single_threaded)
            {
                // The single_threaded free fast path assumes the kept slab's emptied bit is set.
                if (s.kept_empty_slab == k)
                    s.kept_empty_slab = (u32)-1;
            }
        }
    });
    if constexpr (ThreadModel == thread_model::multi_threaded)
    {
        // The deallocate() that empties the kept slab sets no emptied bit, so the kept slab's bit stays set
        // until the slab goes back to the arena.
        if (s.kept_empty_slab != (u32)-1)
        {
            set_bit_with_summaries(s, levels, num_levels, s.kept_empty_slab);
            add_to_emptied_slab_bytes(P, s, s.kept_empty_slab);
        }
    }
}

void merge_and_give_back_empty_slabs(const pool_constants& P, pool_state<thread_model::multi_threaded>& s)
{
    call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) {
        constexpr u32 NumWords = decltype(num_words)::value;
        const bool is_slab_push_in_progress = atomic_load(&s.num_slab_pushes_in_progress, memory_order::acquire);
        merge_deallocated_bits<NumWords>(P, s);
        if (is_slab_push_in_progress)
            merge_deallocated_bits_of_every_slab<NumWords>(P, s);
    });
    // Set for every pool holding an emptied slab. A pool that never created a slab has no bitmap page committed.
    if (s.needs_empty_slab_check)
        give_back_empty_slabs(P, s);
}

template<thread_model ThreadModel>
pool<ThreadModel>::pool(const pool_constants& P) noexcept: P{P} {}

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
            s.deallocation_bitmaps = base + P.deallocation_bitmap_offset;
        s.header_memory = move(header_memory);
        return pool;
    }
}

template<thread_model ThreadModel>
void destroy_pool(pool<ThreadModel>* pool) noexcept
{
    const pool_constants& P = pool->P;
    pool_state<ThreadModel>& s = pool->s;
    if constexpr (ThreadModel == thread_model::multi_threaded)
    {
        if (s.arena)
        {
            if (atomic_load(&s.thread_cache_key, memory_order::relaxed) != (u32)-1)
                free_buffers_of_thread_cache_bins(*pool);
            lock_pool(s);
            call_with_num_bitmap_words(P.num_bitmap_words_per_slab, [&](auto num_words) {
                merge_deallocated_bits<decltype(num_words)::value>(P, s);
            });
            unlock_pool(P, s);
        }
    }
    fm_assert(atomic_load(&s.num_allocated_buffers, memory_order::relaxed) == 0);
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

template u32 find_or_create_nonfull_slab<1>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<2>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<4>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<8>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<16>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<32>(const pool_constants&, pool_state<thread_model::single_threaded>&);
template u32 find_or_create_nonfull_slab<64>(const pool_constants&, pool_state<thread_model::single_threaded>&);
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
template void merge_deallocated_bits<1>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void merge_deallocated_bits<2>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void merge_deallocated_bits<4>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void merge_deallocated_bits<8>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void merge_deallocated_bits<16>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void merge_deallocated_bits<32>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void merge_deallocated_bits<64>(const pool_constants&, pool_state<thread_model::multi_threaded>&);
template void push_slab_to_merge<1>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                    bool) noexcept;
template void push_slab_to_merge<2>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                    bool) noexcept;
template void push_slab_to_merge<4>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                    bool) noexcept;
template void push_slab_to_merge<8>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                    bool) noexcept;
template void push_slab_to_merge<16>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                     bool) noexcept;
template void push_slab_to_merge<32>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                     bool) noexcept;
template void push_slab_to_merge<64>(const pool_constants&, pool_state<thread_model::multi_threaded>&, u32,
                                     bool) noexcept;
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
