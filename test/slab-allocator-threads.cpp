#include "app.hpp"
#include "slab-allocator-common.hpp"
#include "thread-cpu-time.hpp"
#include "compat/slab-allocator.inl"
#include "compat/slab-allocator-std.hpp"
#include "compat/chase-lev-deque.inl"
#include <algorithm>
#include <bit>
#include <chrono>
#include <tuple>
#include <utility>
#include <cr/Array.h>

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

struct tag_repeated_deallocation;
struct tag_batches_after_deallocation;
struct tag_merge_over_summary_words;
struct tag_merge_over_shared_words;
struct tag_lock_free_poisoning;
struct tag_live_bytes_with_deallocating_threads;
struct tag_one_allocating_thread;
struct tag_multi_threaded;
struct tag_thread_cache_buffers_freed_at_thread_exit;
struct tag_thread_cache_buffers_freed_at_resource_destruction;
struct tag_deallocating_while_allocating;
struct tag_guard_pages_with_deallocating_threads;
struct tag_slab_given_back_in_merge;
struct tag_slabs_emptied_while_pool_locked;
struct tag_kept_slab_and_other_slab_emptied_at_once;
struct tag_kept_slab_emptied_again_given_back;
struct tag_kept_slab_emptied_after_empty_slab_check;
struct tag_emptied_slab_bytes_with_deallocating_threads;
struct tag_array_extents_freed_by_other_thread;
struct tag_pools_per_type_created_by_threads;
struct tag_array_freed_during_give_back;
struct tag_arrays_freed_and_allocated_during_decommit;
struct tag_adjacent_extents_decommitted_concurrently;
struct tag_unused_memory_released_during_automatic_decommitting;
struct tag_slabs_given_back_decommitted_with_pool_unlocked;
struct tag_slab_emptied_after_give_back;
struct tag_unused_new_slab_reclaimed;
struct tag_two_threads_allocating_at_once;
struct tag_concurrent_reclamation;
struct tag_array_extent_sizes;
struct tag_fitting_free_extents_at_capacity;
struct tag_committed_slab_count_during_creation;
struct tag_full_reservation_reclaiming_slab_of_locked_pool;
struct tag_full_reservation_taking_extent_freed_while_arena_locked;
struct tag_decommit_pass_started_by_extents_freed_while_recommitting;
struct tag_free_into_slab_with_unfinished_free;
struct tag_free_into_slab_with_unfinished_push;
struct tag_full_reservation_reclaiming_slab_with_unfinished_push;
struct tag_slab_emptied_with_unfinished_push;
struct tag_slab_emptied_while_locked_with_unfinished_push;
struct tag_large_array_deallocated_during_first_slab_creation;
struct tag_concurrent_maintenance;
struct tag_threads_creating_slabs_past_bytes_until_superpages;
struct tag_operator_new_large_buffers;

template<u32 I> struct distinct_16_byte_object { u64 words[2]; };
template<u32 I> struct sparse_pool_object { u64 words[2]; };
struct tag_sparse_pool_pointers;
struct tag_first_slab;
struct tag_32_bit_arena;

template<slab::thread_model Model, u32 Size, u32 Align = 1, bool IsEmptySlabGivenBack = true, bool IsArray = false>
void test_first_slab()
{
    struct alignas(Align) T { char bytes[Size]; };
    constexpr slab::tunables settings{.max_first_slab_bytes = 8 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<tag_first_slab, settings>;
    constexpr auto P = R::template pool_constants<Size, Align>;
    constexpr u32 n = P.num_buffers_in_first_slab + 2 * P.num_buffers_per_slab + 17;
    R r;
    Array<char*> p{NoInit, n}, sorted{NoInit, n};
    auto allocate_object = [&]() {
        if constexpr (IsArray)
            return static_cast<char*>(r.template allocate_array<Align>(Size));
        else
            return static_cast<char*>(r.template allocate<Size, Align, T>());
    };
    auto deallocate_object = [&](char* x) {
        if constexpr (IsArray)
            r.template deallocate_array<Align>(x, Size);
        else
            r.template deallocate<Size, Align, T>(x);
    };
    for (u32 round = 0; round < 3; round++)
    {
        for (u32 i = 0; i < n; i++)
        {
            p[i] = allocate_object();
            fm_assert((uptr)p[i] % Align == 0);
            write_pattern(p[i], Size, 193 + round * n + i);
            sorted[i] = p[i];
            if (!round && i + 1 == P.num_buffers_in_first_slab)
                fm_assert((u64)r.arena().bump_offset * 16 <= P.first_slab_bytes + Align);
        }
        std::sort(sorted.begin(), sorted.end(), [](const char* a, const char* b) { return (uptr)a < (uptr)b; });
        for (u32 i = 1; i < n; i++)
            fm_assert((uptr)sorted[i] - (uptr)sorted[i - 1] >= Size);
        auto free_odd_buffers = [&](u32 t) {
            constexpr u32 num_threads = Model == single_threaded ? 1 : 4;
            for (u32 i = 2 * t + 1; i < n; i += 2 * num_threads)
            {
                fm_assert(has_pattern(p[i], Size, 193 + round * n + i));
                deallocate_object(p[i]);
            }
        };
        if constexpr (Model == single_threaded)
            free_odd_buffers(0);
        else
            run_threads<4>(free_odd_buffers);
        r.release_unused_memory();
        for (u32 i = 0; i < n; i += 2)
            fm_assert(has_pattern(p[i], Size, 193 + round * n + i));
        for (u32 i = 1; i < n; i += 2)
        {
            p[i] = allocate_object();
            write_pattern(p[i], Size, 197 + round * n + i);
        }
        for (u32 i = 0; i < n; i++)
        {
            fm_assert(has_pattern(p[i], Size, (i % 2 ? 197 : 193) + round * n + i));
            deallocate_object(p[i]);
        }
        r.release_unused_memory();
        if constexpr (!IsArray)
        {
            fm_assert((r.template num_allocated_buffers<Size, Align, T>() == 0));
            fm_assert((r.template num_committed_slabs<Size, Align, T>() == 0));
        }
    }
}

template<slab::thread_model Model, u32... I>
void test_first_slab_sizes(std::integer_sequence<u32, I...>)
{
    (test_first_slab<Model, 16u << I>(), ...);
    test_first_slab<Model, 48>();
    test_first_slab<Model, 7172>();
    test_first_slab<Model, 32768>();
    test_first_slab<Model, 49152>();
    test_first_slab<Model, 8192, 8192>();
    test_first_slab<Model, 48, 16, false>();
    test_first_slab<Model, 48, 16, true, true>();
    test_first_slab<Model, 32768, 8192, false, true>();
}

void test_32_bit_arena_capacity()
{
    if constexpr (sizeof(void*) == 4)
    {
        constexpr slab::tunables settings{.bytes_until_superpages = slab::tunables::no_superpages,
                                          .buffer_source = slab::buffer_source::slabs};
        using R = slab::memory_resource<tag_32_bit_arena, settings>;
        static_assert(settings.arena_reservation_bytes >= 128 << 20);
        R r;
        char* p[35];
        for (u32 i = 0; i < std::size(p); i++)
        {
            p[i] = static_cast<char*>(r.allocate_array<16>(2 << 20));
            write_pattern(p[i], 2 << 20, 193 + i);
        }
        for (u32 i = 0; i < std::size(p); i++)
        {
            fm_assert(has_pattern(p[i], 2 << 20, 193 + i));
            r.deallocate_array<16>(p[i], 2 << 20);
        }
        r.release_unused_memory();
        fm_assert(r.arena().num_allocated_array_extents == 0);
    }
}

using Deque = ChaseLevDeque<stamped_buffer>;

void test_repeated_deallocation()
{
    using R = slab::memory_resource<tag_repeated_deallocation, without_guard_pages(multi_threaded)>;
    R r;
    const slab::allocator<stamped_buffer, R> a{&r};
    for (u32 i = 0; i < 2000; i++)
    {
        stamped_buffer* const p = a.construct();
        write_stamp(*p, i);
        fm_assert(read_stamp(*p) == i);
        a.destroy(p);
    }
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() <= 1);
}

template<slab::thread_model Model>
void test_batches_after_deallocation()
{
    using R = slab::memory_resource<tag_batches_after_deallocation, without_guard_pages(Model)>;
    R r;
    const slab::allocator<stamped_buffer, R> a{&r};
    stamped_buffer* p[131];
    for (u32 round = 0; round < 17; round++)
    {
        for (u32 i = 0; i < std::size(p); i++)
        {
            p[i] = a.construct();
            write_stamp(*p[i], round * (u32)std::size(p) + i);
        }
        for (u32 i = 0; i < std::size(p); i++)
        {
            fm_assert(read_stamp(*p[i]) == round * std::size(p) + i);
            a.destroy(p[i]);
        }
    }
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() <= 1);
}

void test_merge_over_summary_words()
{
    using R = slab::memory_resource<tag_merge_over_summary_words, without_guard_pages(multi_threaded)>;
    R r;
    const slab::allocator<test_object<16>, R> a{&r};
    constexpr u32 num_buffers_per_slab = 4096, n = 9 * num_buffers_per_slab;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 16, i);
    }

    constexpr u32 num_slabs = n / num_buffers_per_slab, num_freed = n - num_slabs;
    Array<u32> order{NoInit, num_freed};
    for (u32 i = 0, k = 0; i < n; i++)
        if (i % num_buffers_per_slab != 0)
            order[k++] = i;
    shuffle(order, 0x5851f42d4c957f2d);
    for (u32 k = 0; k < num_freed / 2; k++)
        a.deallocate(p[order[k]]);
    fm_assert(a.num_allocated_buffers() == n - num_freed / 2);
    for (u32 k = num_freed / 2; k < num_freed; k++)
        a.deallocate(p[order[k]]);
    fm_assert(a.num_allocated_buffers() == num_slabs && a.num_committed_slabs() == num_slabs);

    for (u32 i = 0; i < n; i++)
        if (i % num_buffers_per_slab != 0)
        {
            p[i] = allocate_bytes(a);
            write_pattern(p[i], 16, n + i);
        }
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(has_pattern(p[i], 16, i % num_buffers_per_slab != 0 ? n + i : i));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

bool is_freed_by_merge_test(u32 i, u32 num_buffers_per_slab)
{
    const u32 slab = i / num_buffers_per_slab;
    if (slab == 3 || slab == 7 || slab == 8 || slab == 12)
        return i % num_buffers_per_slab != 0;
    else
        return (slab == 0 || slab == 5 || slab == 10 || slab == 16) && i % num_buffers_per_slab == 4;
}

void test_merge_over_shared_words()
{
    using T = u32_array<1793>;
    using R = slab::memory_resource<tag_merge_over_shared_words, without_guard_pages(multi_threaded)>;
    R r;
    const slab::allocator<T, R> a{&r};
    constexpr u32 buffer_bytes = 7184, num_buffers_per_slab = 9, slab_bytes = 64656, num_slabs = 17;
    constexpr u32 n = num_slabs * num_buffers_per_slab;
    static_assert(sizeof(T) == 7172 && n == 153);
    static_assert(R::pool_constants<sizeof(T), alignof(T)>.buffer_bytes == buffer_bytes);
    static_assert(R::pool_constants<sizeof(T), alignof(T)>.slab_bytes == slab_bytes);
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], sizeof(T), i);
    }
    fm_assert(a.num_committed_slabs() == num_slabs);

    u32 freed[n], order[n];
    u32 num_freed = 0;
    for (u32 i = 0; i < n; i++)
        if (is_freed_by_merge_test(i, num_buffers_per_slab))
            freed[num_freed++] = i;
    fm_assert(num_freed == 36);
    std::copy_n(freed, num_freed, order);
    shuffle({order, num_freed}, 0x14057b7ef767814f);
    for (u32 k = 0; k < num_freed; k++)
        a.deallocate(p[order[k]]);
#if fm_ASAN
    for (u32 slab : {0u, 3u, 5u, 10u, 16u})
        for (u32 i = slab * num_buffers_per_slab; i < (slab + 1) * num_buffers_per_slab; i++)
        {
            fm_assert(is_poisoned(p[i] + 16) == is_freed_by_merge_test(i, num_buffers_per_slab));
            fm_assert(is_poisoned(p[i] + sizeof(T)) && is_poisoned(p[i] + buffer_bytes - 1));
        }
#endif
    fm_assert(a.num_allocated_buffers() == 117);

    for (u32 k = 0; k < num_freed; k++)
    {
        char* const q = allocate_bytes(a);
        p[freed[k]] = q;
        write_pattern(q, sizeof(T), n + freed[k]);
#if fm_ASAN
        fm_assert(!is_poisoned(q + 16) && !is_poisoned(q + sizeof(T) - 1) && is_poisoned(q + sizeof(T)));
#endif
    }
    fm_assert(a.num_committed_slabs() == num_slabs);
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(has_pattern(p[i], sizeof(T), is_freed_by_merge_test(i, num_buffers_per_slab) ? n + i : i));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_lock_free_poisoning()
{
#if fm_ASAN
    using R = slab::memory_resource<tag_lock_free_poisoning, without_guard_pages(multi_threaded)>;
    R r;
    const slab::allocator<test_object<64>, R> a{&r};
    char* const p = allocate_bytes(a);
    char* const q = allocate_bytes(a);
    a.deallocate(p);
    fm_assert(is_poisoned(p) && is_poisoned(p + 63) && !is_poisoned(q));
    a.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0);
#endif
}

void test_live_bytes_with_deallocating_threads()
{
    using R = slab::memory_resource<tag_live_bytes_with_deallocating_threads, without_guard_pages(multi_threaded)>;
    R r;
    const slab::allocator<stamped_12_byte_buffer, R> a{&r};
    constexpr u32 num_threads = 4, num_rounds = 800, num_buffers_per_round = 24;
    run_threads<num_threads>([&a](u32 t) {
        stamped_12_byte_buffer* buffers[num_buffers_per_round];
        for (u32 k = 0; k < num_rounds; k++)
        {
            const u32 serial = (t * num_rounds + k) * num_buffers_per_round;
            for (u32 i = 0; i < num_buffers_per_round; i++)
            {
                buffers[i] = a.construct();
                write_stamp(*buffers[i], serial + i);
            }
            for (u32 i = 0; i < num_buffers_per_round; i++)
            {
                fm_assert(read_stamp(*buffers[i]) == serial + i);
                a.destroy(buffers[i]);
            }
        }
    });
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_one_allocating_thread()
{
    using R = slab::memory_resource<tag_one_allocating_thread, without_guard_pages(multi_threaded)>;
    R r;
    const slab::allocator<stamped_buffer, R> a{&r};
    constexpr u32 num_buffers = 40000, num_deallocating_threads = 3, max_buffers_out = 256;

    Array<u8> seen{ValueInit, num_buffers};
    volatile u32 num_buffers_out = 0;
    volatile u8 is_allocating_done = 0;
    ChaseLevBufferPool pool;
    Deque q{pool};

    auto check_stamp_and_destroy = [&](stamped_buffer* b) {
        const u32 serial = read_stamp(*b);
        fm_assert(serial < num_buffers);
        fm_assert(atomic_fetch_add(&seen[serial], u8{1}) == 0);
        a.destroy(b);
        atomic_fetch_sub(&num_buffers_out, 1u);
    };

    run_threads<num_deallocating_threads + 1>([&](u32 i) {
        if (i == 0)
        {
            for (u32 serial = 0; serial < num_buffers; serial++)
            {
                while (atomic_load(&num_buffers_out) > max_buffers_out)
                    std::this_thread::yield();
                stamped_buffer* const b = a.construct();
                write_stamp(*b, serial);
                atomic_fetch_add(&num_buffers_out, 1u);
                q.push(b);
            }
            atomic_store(&is_allocating_done, u8{1});
            while (stamped_buffer* const b = q.take())
                check_stamp_and_destroy(b);
        }
        else
        {
            for (;;)
            {
                if (stamped_buffer* const b = q.steal())
                    check_stamp_and_destroy(b);
                else if (atomic_load(&is_allocating_done))
                    break;
                else
                    std::this_thread::yield();
            }
        }
    });

    for (u32 i = 0; i < num_buffers; i++)
        fm_assert(seen[i] == 1);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<typename R>
void test_multi_threaded()
{
    R r;
    const slab::allocator<stamped_buffer, R> a{&r};
    constexpr u32 num_threads = 4, num_rounds = 2000, num_buffers_per_round = 16, max_buffers_out = 64;
    constexpr u32 num_buffers_per_thread = num_rounds * num_buffers_per_round;
    constexpr u32 num_buffers = num_threads * num_buffers_per_thread;

    Array<u8> seen{ValueInit, num_buffers};
    volatile u32 num_buffers_out[num_threads] = {};
    volatile u8 is_done[num_threads] = {};
    ChaseLevBufferPool pool;
    Deque q0{pool}, q1{pool}, q2{pool}, q3{pool};
    Deque* const queues[num_threads] = {&q0, &q1, &q2, &q3};

    auto check_stamp_and_destroy = [&](stamped_buffer* b, u32 owner) {
        const u32 serial = read_stamp(*b);
        fm_assert(serial / num_buffers_per_thread == owner);
        fm_assert(atomic_fetch_add(&seen[serial], u8{1}) == 0);
        a.destroy(b);
    };

    run_threads<num_threads>([&](u32 t) {
        const u32 previous = (t + num_threads - 1) % num_threads;
        Deque& own_queue = *queues[t];
        auto release_from_previous = [&] {
            if (stamped_buffer* const b = queues[previous]->steal())
            {
                check_stamp_and_destroy(b, previous);
                atomic_fetch_sub(&num_buffers_out[previous], 1u);
                return true;
            }
            else
                return false;
        };

        for (u32 k = 0; k < num_rounds; k++)
        {
            stamped_buffer* buffers[num_buffers_per_round];
            for (u32 i = 0; i < num_buffers_per_round; i++)
            {
                buffers[i] = a.construct();
                write_stamp(*buffers[i], t * num_buffers_per_thread + k * num_buffers_per_round + i);
            }
            for (u32 i = 0; i < num_buffers_per_round / 2; i++)
                check_stamp_and_destroy(buffers[i], t);
            for (u32 i = num_buffers_per_round / 2; i < num_buffers_per_round; i++)
            {
                atomic_fetch_add(&num_buffers_out[t], 1u);
                own_queue.push(buffers[i]);
            }
            while (atomic_load(&num_buffers_out[t]) > max_buffers_out)
                if (!release_from_previous())
                    std::this_thread::yield();
        }
        atomic_store(&is_done[t], u8{1});
        while (release_from_previous() || !atomic_load(&is_done[previous]) ||
               atomic_load(&num_buffers_out[previous]))
            std::this_thread::yield();
        while (stamped_buffer* const b = own_queue.take())
        {
            check_stamp_and_destroy(b, t);
            atomic_fetch_sub(&num_buffers_out[t], 1u);
        }
    });

    for (u32 i = 0; i < num_buffers; i++)
        fm_assert(seen[i] == 1);
    fm_assert(a.num_allocated_buffers() == 0);
}

constexpr slab::tunables with_thread_cache(slab::tunables tunables)
{
    tunables.has_thread_cache = true;
    return tunables;
}

void test_thread_cache_buffers_freed_at_thread_exit()
{
    using R = slab::memory_resource<tag_thread_cache_buffers_freed_at_thread_exit,
                                    with_thread_cache(without_guard_pages(multi_threaded))>;
    R r;
    run_threads<2>([&](u32 i) {
        // volatile keeps the size from constant folding, so allocate_array() goes through allocate_array_buffer.
        volatile usize array_bytes = 48 + i;
        void* buffers[100];
        void* arrays[100];
        for (void*& p : buffers)
            p = r.allocate<64, 8>();
        for (void*& p : arrays)
            p = r.allocate_array<8>(array_bytes);
        for (void* p : buffers)
            r.deallocate<64, 8>(p);
        for (void* p : arrays)
            r.deallocate_array<8>(p, array_bytes);
        fm_assert(r.num_allocated_buffers() > 0);
    });
    fm_assert(r.num_allocated_buffers() == 0);
}

void test_thread_cache_buffers_freed_at_resource_destruction()
{
    using R = slab::memory_resource<tag_thread_cache_buffers_freed_at_resource_destruction,
                                    with_thread_cache(without_guard_pages(multi_threaded))>;
    auto* const r = new R;
    std::latch is_buffer_cached{1}, is_resource_destroyed{1};
    std::thread t{[&] {
        r->deallocate<64, 8>(r->allocate<64, 8>());
        is_buffer_cached.count_down();
        is_resource_destroyed.wait();
        // The destroyed resource's bin stays until thread exit, beside the new resource's bin.
        R r2;
        r2.deallocate<64, 8>(r2.allocate<64, 8>());
    }};
    is_buffer_cached.wait();
    // Fails in destroy_pool() unless the thread's cached buffers went back to the pool.
    delete r;
    is_resource_destroyed.count_down();
    t.join();
}

constexpr slab::tunables with_8_kib_slabs(slab::thread_model thread_model, bool is_empty_slab_given_back)
{
    slab::tunables tunables = without_guard_pages(thread_model);
    tunables.max_slab_bytes = 8 << 10;
    tunables.is_empty_slab_given_back = is_empty_slab_given_back;
    return tunables;
}

template<slab::thread_model Model, bool IsEmptySlabGivenBack>
void test_deallocating_while_allocating()
{
    using R = slab::memory_resource<tag_deallocating_while_allocating,
                                    with_8_kib_slabs(Model, IsEmptySlabGivenBack)>;
    R r;
    const slab::allocator<stamped_buffer, R> a{&r};
    constexpr u32 num_deallocating_threads = 3, num_buffers_per_thread = 4096;
    constexpr u32 num_buffers = num_deallocating_threads * num_buffers_per_thread;

    Array<stamped_buffer*> old_buffers{NoInit, num_buffers}, new_buffers{NoInit, num_buffers};
    for (u32 i = 0; i < num_buffers; i++)
    {
        old_buffers[i] = a.construct();
        write_stamp(*old_buffers[i], i);
    }
    run_threads<num_deallocating_threads + 1>([&](u32 t) {
        if (t == 0)
        {
            for (u32 i = 0; i < num_buffers; i++)
            {
                new_buffers[i] = a.construct();
                write_stamp(*new_buffers[i], num_buffers + i);
            }
        }
        else
        {
            for (u32 i = (t - 1) * num_buffers_per_thread; i < t * num_buffers_per_thread; i++)
            {
                fm_assert(read_stamp(*old_buffers[i]) == i);
                a.destroy(old_buffers[i]);
            }
        }
    });
    for (u32 i = 0; i < num_buffers; i++)
    {
        fm_assert(read_stamp(*new_buffers[i]) == num_buffers + i);
        a.destroy(new_buffers[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_guard_pages_with_deallocating_threads()
{
    constexpr u32 num_threads = 4, num_buffers = 1024;
    constexpr slab::tunables tunables{.thread_model = multi_threaded,
                                     .buffer_source = slab::buffer_source::guard_pages};
    using R = slab::memory_resource<tag_guard_pages_with_deallocating_threads, tunables>;
    R r;
    char* p[num_buffers];
    for (u32 i = 0; i < num_buffers; i++)
        p[i] = static_cast<char*>(r.allocate<64, 8>());
    run_threads<num_threads>([&](u32 t) {
        for (u32 i = t; i < num_buffers; i += num_threads)
            r.deallocate<64, 8>(p[i]);
    });
    fm_assert(r.num_allocated_buffers<64, 8>() == 0);
}

template<slab::thread_model Model>
void test_slab_given_back_in_merge()
{
    using R = slab::memory_resource<tag_slab_given_back_in_merge, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<48>, R> b{&r};
    constexpr u32 num_buffers_per_slab = 64, n = 3 * num_buffers_per_slab;
    char* p[n];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    const u32 bump_offset = r.arena().bump_offset;
    run_threads<1>([&](u32) {
        for (u32 i = num_buffers_per_slab; i < n; i++)
            a.deallocate(p[i]);
    });
    fm_assert(a.num_committed_slabs() == 2);
    char* const q = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);
    write_pattern(q, 48, 193);
    fm_assert(has_pattern(q, 48, 193));
    b.deallocate(q);
    for (u32 i = 0; i < num_buffers_per_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_slabs_emptied_while_pool_locked()
{
    using R = slab::memory_resource<tag_slabs_emptied_while_pool_locked, without_guard_pages(multi_threaded)>;
    constexpr auto& P = R::template pool_constants<1024, 1>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr u32 n = P.num_buffers_in_first_slab + 2 * P.num_buffers_per_slab;
    char* p[n];
    for (char*& x : p)
        x = allocate_bytes(a);
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.template pool_state<1024, 1, test_object<1024>>());
    fm_assert(s.num_slabs_created == 3);
    slab::detail::lock_pool(s);
    run_threads<1>([&](u32) {
        for (u32 i = P.num_buffers_in_first_slab; i < n; i++)
            a.deallocate(p[i]);
    });
    fm_assert(s.num_given_back_slabs == 0);
    // The pool keeps one of the two empty slabs.
    slab::detail::unlock_pool(P, s);
    fm_assert(s.num_given_back_slabs == 1);
    for (u32 i = 0; i < P.num_buffers_in_first_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_kept_slab_and_other_slab_emptied_at_once()
{
    constexpr slab::tunables settings{.max_slab_bytes = 8 << 10, .max_first_slab_bytes = 8 << 10,
                                     .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_kept_slab_and_other_slab_emptied_at_once, settings>;
    constexpr auto& P = R::template pool_constants<1024, 1>;
    static_assert(P.num_buffers_in_first_slab == P.num_buffers_per_slab);
    constexpr u32 n = P.num_buffers_per_slab;
    for (u32 i = 0; i < 1024; i++)
    {
        R r;
        const slab::allocator<test_object<1024>, R> a{&r};
        char* k[n];
        char* m[n];
        for (char*& x : k)
            x = allocate_bytes(a);
        for (char*& x : m)
            x = allocate_bytes(a);
        for (char* x : k)
            a.deallocate(x);
        for (u32 j = 1; j < n; j++)
            a.deallocate(m[j]);
        char* const p = allocate_bytes(a);
        fm_assert(p >= k[0] && p <= k[n - 1]);
        run_threads<2>([&](u32 t) {
            if (t == 0)
            {
                // Thread 0's free lands at each point of thread 1's merge as the delay varies.
                for (u32 j = 0; j < i % 256; j++)
                    cpu_relax();
                a.deallocate(p);
            }
            else
                a.deallocate(m[0]);
        });
        // num_committed_slabs() would merge first, giving back an empty slab the frees left unmerged.
        const auto& s = *r.template pool_state<1024, 1, test_object<1024>>();
        fm_assert(s.num_slabs_created - s.num_given_back_slabs == 1);
    }
}

// The second free empties the kept slab without merging, then another pool's slab creation finds no free extent.
void test_kept_slab_emptied_again_given_back()
{
    constexpr slab::tunables settings{.thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<tag_kept_slab_emptied_again_given_back, settings>;
    R r;
    r.deallocate<16, 16>(r.allocate<16, 16>());
    r.deallocate<16, 16>(r.allocate<16, 16>());
    void* const p = r.allocate<32, 16>();
    const auto& s = *r.template pool_state<16, 16>();
    fm_assert(s.num_slabs_created - s.num_given_back_slabs == 0);
    r.deallocate<32, 16>(p);
}

// Another pool's slab creation finds the kept slab in use. The free that empties it later neither merges
// nor lists the pool.
void test_kept_slab_emptied_after_empty_slab_check()
{
    constexpr slab::tunables settings{.thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<tag_kept_slab_emptied_after_empty_slab_check, settings>;
    R r;
    r.deallocate<16, 16>(r.allocate<16, 16>());
    void* const p = r.allocate<16, 16>();
    void* const q = r.allocate<32, 16>();
    r.deallocate<16, 16>(p);
    void* const v = r.allocate<48, 16>();
    const auto& s = *r.template pool_state<16, 16>();
    fm_assert(s.num_slabs_created - s.num_given_back_slabs == 0);
    r.deallocate<32, 16>(q);
    r.deallocate<48, 16>(v);
}

template<bool IsEmptySlabGivenBack>
void test_emptied_slab_bytes_with_deallocating_threads()
{
    constexpr slab::tunables settings{.max_first_slab_bytes = 64 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<tag_emptied_slab_bytes_with_deallocating_threads, settings>;
    constexpr u32 num_threads = 4, num_pools = 4, num_slabs_per_pool = 9, num_slabs_emptied_first = 7;
    constexpr u32 slab_bytes = 65536;
    static_assert(num_pools * num_slabs_emptied_first * slab_bytes <=
                      settings.emptied_slab_byte_reclaim_threshold &&
                  num_pools * num_slabs_per_pool * slab_bytes >
                      settings.emptied_slab_byte_reclaim_threshold);
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<2048>, R> b{&r};
    const slab::allocator<test_object<4096>, R> c{&r};
    const slab::allocator<test_object<8192>, R> d{&r};
    std::array<std::array<char*, num_slabs_per_pool * 64>, num_pools> buffers;
    auto for_each_pool = [&](auto&& f) {
        f(a, buffers[0], 64u);
        f(b, buffers[1], 32u);
        f(c, buffers[2], 16u);
        f(d, buffers[3], 8u);
    };
    auto deallocate_buffers_of_slabs = [&](u32 from, u32 to) {
        run_threads<num_threads>([&](u32 t) {
            for_each_pool([&](const auto& alloc, const auto& p, u32 num_buffers_per_slab) {
                for (u32 i = from * num_buffers_per_slab + t; i < to * num_buffers_per_slab; i += num_threads)
                    alloc.deallocate(p[i]);
            });
        });
    };
    auto bytes_of_emptied_slabs = [&] {
        const slab::detail::pool_state<multi_threaded>* const states[] = {
            r.template pool_state<1024, 1, test_object<1024>>(), r.template pool_state<2048, 1, test_object<2048>>(),
            r.template pool_state<4096, 1, test_object<4096>>(), r.template pool_state<8192, 1, test_object<8192>>()};
        usize bytes = 0;
        for (const auto* s : states)
            for (u32 k = 0; k < s->num_slabs_created; k++)
                if (s->emptied_slab_bitmap[0][k / 64] & u64{1} << (k % 64))
                    bytes += slab_bytes;
        return bytes;
    };
    auto check_slabs = [&](u32 num_emptied_slabs, u32 num_committed_slabs_per_pool) {
        fm_assert(r.arena().emptied_slab_bytes == bytes_of_emptied_slabs());
        for_each_pool([&](const auto& alloc, const auto&, u32) {
            fm_assert(alloc.num_committed_slabs() == num_committed_slabs_per_pool);
        });
        fm_assert(r.arena().emptied_slab_bytes == bytes_of_emptied_slabs());
        fm_assert(r.arena().emptied_slab_bytes == num_emptied_slabs * slab_bytes);
    };
    for_each_pool([](const auto& alloc, auto& p, u32 num_buffers_per_slab) {
        for (u32 i = 0; i < num_slabs_per_pool * num_buffers_per_slab; i++)
            p[i] = allocate_bytes(alloc);
    });
    deallocate_buffers_of_slabs(0, num_slabs_emptied_first);
    if constexpr (IsEmptySlabGivenBack)
        check_slabs(num_pools, num_slabs_per_pool - num_slabs_emptied_first + 1);
    else
        check_slabs(num_pools * num_slabs_emptied_first, num_slabs_per_pool);
    const u32 bump_offset = r.arena().bump_offset;
    void* const first_array = r.template allocate_array<16>(slab_bytes);
    if constexpr (IsEmptySlabGivenBack)
        check_slabs(num_pools, num_slabs_per_pool - num_slabs_emptied_first + 1);
    else
    {
        fm_assert(r.arena().bump_offset > bump_offset);
        check_slabs(num_pools * num_slabs_emptied_first, num_slabs_per_pool);
    }
    deallocate_buffers_of_slabs(num_slabs_emptied_first, num_slabs_per_pool);
    if constexpr (IsEmptySlabGivenBack)
        check_slabs(num_pools, 1);
    else
        check_slabs(num_pools * num_slabs_per_pool, num_slabs_per_pool);
    const u32 bump_offset_before_second_array = r.arena().bump_offset;
    void* const second_array = r.template allocate_array<16>(slab_bytes);
    fm_assert(r.arena().bump_offset == bump_offset_before_second_array);
    if constexpr (IsEmptySlabGivenBack)
        check_slabs(num_pools, 1);
    else
        check_slabs(0, 0);
    r.template deallocate_array<16>(first_array, slab_bytes);
    r.template deallocate_array<16>(second_array, slab_bytes);
}

template<slab::thread_model Model, usize Align>
void test_array_extent_sizes()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = usize{128} << 20, .max_slab_bytes = 8192,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_array_extent_sizes, settings>;
    R r;
    constexpr u32 sizes[] = {8193, 12289, 16387, 32769, 65539, (16 << 20) - 1, 16 << 20,
                            (16 << 20) + 1, 32 << 20};
    char* p[std::size(sizes)];
    for (u32 round = 0; round < 3; round++)
    {
        for (u32 i = 0; i < std::size(sizes); i++)
        {
            p[i] = static_cast<char*>(r.template allocate_array<Align>(sizes[i]));
            fm_assert((uptr)p[i] % Align == 0);
            write_pattern(p[i], sizes[i], 193 + i + round * 17);
        }
        auto deallocate = [&] {
            for (u32 i = 0; i < std::size(sizes); i++)
            {
                fm_assert(has_pattern(p[i], sizes[i], 193 + i + round * 17));
                r.template deallocate_array<Align>(p[i], sizes[i]);
            }
        };
        if constexpr (Model == single_threaded)
            deallocate();
        else
            run_threads<1>([&](u32) { deallocate(); });
        if (round == 1)
            r.release_unused_memory();
    }
    void* const zero = r.template allocate_array<Align>(0);
    r.template deallocate_array<Align>(zero, 0);
}

template<slab::thread_model Model>
void test_array_extents_freed_by_other_thread()
{
    using R = slab::memory_resource<tag_array_extents_freed_by_other_thread, without_guard_pages(Model)>;
    R r;
    slab::std_allocator<char, R> a{&r};
    constexpr u32 n = 512, bytes = 65536;
    Array<char*> p{NoInit, n}, q{NoInit, n};
    for (u32 i = 0; i < n; i++)
        p[i] = a.allocate(bytes);
    run_threads<2>([&](u32 t) {
        for (u32 i = 0; i < n; i++)
            if (t == 0)
                a.deallocate(p[i], bytes);
            else
            {
                q[i] = a.allocate(bytes);
                write_pattern(q[i], 64, i);
            }
    });
    check_buffers(q, bytes);
    for (u32 i = 0; i < n; i++)
        fm_assert(has_pattern(q[i], 64, i));

    Array<uptr> extent_starts{NoInit, 2 * n};
    for (u32 i = 0; i < n; i++)
    {
        extent_starts[i] = (uptr)p[i];
        extent_starts[n + i] = (uptr)q[i];
    }
    std::sort(extent_starts.begin(), extent_starts.end());
    const u32 num_extents = (u32)(std::unique(extent_starts.begin(), extent_starts.end()) - extent_starts.begin());
    const uptr first_extent_start = extent_starts[0], last_extent_end = extent_starts[num_extents - 1] + bytes;
    run_threads<1>([&](u32) {
        for (char* x : q)
            a.deallocate(x, bytes);
    });
    // Each deallocate() freed its extent before returning.
    fm_assert(r.arena().lock_and_first_pending_extent == (u32)-1);
    // Every extent is free now, so each of these arrays must reuse one.
    Array<char*> reused{NoInit, num_extents};
    for (char*& x : reused)
    {
        x = a.allocate(bytes);
        fm_assert((uptr)x >= first_extent_start && (uptr)x + bytes <= last_extent_end);
    }
    check_buffers(reused, bytes);
    run_threads<1>([&](u32) {
        for (char* x : reused)
            a.deallocate(x, bytes);
    });
    p[0] = a.allocate(2 * bytes);
    fm_assert((uptr)p[0] >= first_extent_start && (uptr)p[0] + 2 * bytes <= last_extent_end);
    write_pattern(p[0], 2 * bytes, 197);
    fm_assert(has_pattern(p[0], 2 * bytes, 197));
    a.deallocate(p[0], 2 * bytes);
}

constexpr u32 array_freed_during_give_back_bytes = 2 << 20;
void* array_freed_during_give_back = nullptr;
void (*original_give_back_empty_slabs)(void* resource) noexcept = nullptr;
u32 num_committed_slab_queries = 0;

template<typename R>
void check_committed_slab_count_then_give_back_empty_slabs(void* resource) noexcept
{
    run_threads<1>([resource](u32) {
        fm_assert((static_cast<R*>(resource)->template num_committed_slabs<16, 16>() == 0));
        num_committed_slab_queries++;
    });
    original_give_back_empty_slabs(resource);
}

void test_committed_slab_count_during_creation()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<tag_committed_slab_count_during_creation, settings>;
    R r;
    void* p = r.allocate<16, 16>();
    r.deallocate<16, 16>(p);
    r.release_unused_memory();
    fm_assert((r.num_committed_slabs<16, 16>() == 0));

    void* const other = r.allocate<64, 16>();
    void* const pending = r.allocate<128, 16>();
    r.deallocate<128, 16>(pending);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs = arena.give_back_empty_slabs;
    arena.give_back_empty_slabs = &check_committed_slab_count_then_give_back_empty_slabs<R>;
    num_committed_slab_queries = 0;
    p = r.allocate<16, 16>();
    arena.give_back_empty_slabs = original_give_back_empty_slabs;
    fm_assert(num_committed_slab_queries == 1);
    fm_assert((r.num_committed_slabs<16, 16>() == 1));
    r.deallocate<16, 16>(p);
    r.deallocate<64, 16>(other);
    r.release_unused_memory();
    fm_assert((r.num_committed_slabs<16, 16>() == 0));
}

void (*original_give_back_empty_slabs_of_all_pools)(void* resource, bool should_wait_for_held_locks) noexcept = nullptr;
// Calls of arena::give_back_empty_slabs_of_all_pools with should_wait_for_held_locks set.
u32 num_calls_waiting_for_held_locks = 0;
// In thread_cpu_time() units.
u64 cpu_time_of_calls_waiting_for_held_locks = 0;

void count_then_give_back_empty_slabs_of_all_pools(void* resource, bool should_wait_for_held_locks) noexcept
{
    if (should_wait_for_held_locks)
    {
        atomic_fetch_add(&num_calls_waiting_for_held_locks, 1u, memory_order::release);
        const u64 cpu_time_at_call = Test::thread_cpu_time();
        original_give_back_empty_slabs_of_all_pools(resource, true);
        cpu_time_of_calls_waiting_for_held_locks += Test::thread_cpu_time() - cpu_time_at_call;
    }
    else
        original_give_back_empty_slabs_of_all_pools(resource, false);
}

// Returns the CPU time in seconds that the call waiting for held locks used.
double run_full_reservation_reclaiming_slab_of_locked_pool(std::chrono::milliseconds lock_hold_time,
                                                           double cpu_time_units_per_second)
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_full_reservation_reclaiming_slab_of_locked_pool, settings>;
    constexpr auto& P = R::template pool_constants<16, 16>;
    R r;
    r.deallocate<16, 16>(r.allocate<16, 16>());
    fm_assert((r.num_committed_slabs<16, 16>() == 1));
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.template pool_state<16, 16>());
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs_of_all_pools = arena.give_back_empty_slabs_of_all_pools;
    arena.give_back_empty_slabs_of_all_pools = &count_then_give_back_empty_slabs_of_all_pools;
    num_calls_waiting_for_held_locks = 0;
    cpu_time_of_calls_waiting_for_held_locks = 0;
    u8 is_pool_locked = 0, is_array_allocated = 0;
    std::thread t{[&] {
        slab::detail::lock_pool(s);
        atomic_store(&is_pool_locked, u8{1}, memory_order::release);
        while (!atomic_load(&num_calls_waiting_for_held_locks, memory_order::acquire) &&
               !atomic_load(&is_array_allocated, memory_order::acquire))
            std::this_thread::yield();
        std::this_thread::sleep_for(lock_hold_time);
        slab::detail::unlock_pool(P, s);
    }};
    while (!atomic_load(&is_pool_locked, memory_order::acquire))
        std::this_thread::yield();
    void* const p = r.allocate_array<16>(1 << 20);
    atomic_store(&is_array_allocated, u8{1}, memory_order::release);
    t.join();
    arena.give_back_empty_slabs_of_all_pools = original_give_back_empty_slabs_of_all_pools;
    fm_assert(num_calls_waiting_for_held_locks != 0);
    fm_assert((r.num_committed_slabs<16, 16>() == 0));
    r.deallocate_array<16>(p, 1 << 20);
    return (double)cpu_time_of_calls_waiting_for_held_locks / cpu_time_units_per_second;
}

// Another thread holds a pool's lock while an array allocation finds the reservation used up.
void test_full_reservation_reclaiming_slab_of_locked_pool()
{
    const double cpu_time_units_per_second = Test::cpu_time_rate();
    fm_assert(cpu_time_units_per_second > 0);
    constexpr u32 lock_hold_times_ms[] = {50, 100, 2000};
    // Besides spinning in lock_pool() while the pool is locked, the call waiting for held locks takes under 1 ms.
    constexpr double min_cpu_seconds_in_waiting_call = 0.010;
    double cpu_seconds_in_waiting_call = 0;
    for (u32 ms : lock_hold_times_ms)
        if (cpu_seconds_in_waiting_call < min_cpu_seconds_in_waiting_call)
            cpu_seconds_in_waiting_call = run_full_reservation_reclaiming_slab_of_locked_pool(
                std::chrono::milliseconds{ms}, cpu_time_units_per_second);
    if (cpu_seconds_in_waiting_call < min_cpu_seconds_in_waiting_call)
        fm_abort("the call waiting for held locks used %.2f ms of CPU time", cpu_seconds_in_waiting_call * 1000);
}

constexpr u64 arena_lock_bit = u64{1} << 32;
void* array_freed_while_arena_locked = nullptr;
constexpr u32 array_freed_while_arena_locked_bytes = 512 << 10;

// Leaves the array's extent on the pending list for the caller's next hold of the arena's lock, as another
// thread's free during that hold would.
template<typename R>
void give_back_empty_slabs_then_free_array_while_arena_locked(void* resource, bool should_wait_for_held_locks) noexcept
{
    original_give_back_empty_slabs_of_all_pools(resource, should_wait_for_held_locks);
    if (should_wait_for_held_locks)
    {
        auto& r = *static_cast<R*>(resource);
        auto& arena = const_cast<slab::detail::arena&>(r.arena());
        atomic_fetch_or(&arena.lock_and_first_pending_extent, arena_lock_bit, memory_order::acquire);
        r.template deallocate_array<16>(array_freed_while_arena_locked, array_freed_while_arena_locked_bytes);
        atomic_fetch_and(&arena.lock_and_first_pending_extent, ~arena_lock_bit, memory_order::release);
    }
}

void test_full_reservation_taking_extent_freed_while_arena_locked()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_full_reservation_taking_extent_freed_while_arena_locked, settings>;
    constexpr u32 bytes = 3 << 18;
    static_assert(bytes + array_freed_while_arena_locked_bytes > settings.arena_reservation_bytes);
    R r;
    array_freed_while_arena_locked = r.allocate_array<16>(array_freed_while_arena_locked_bytes);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs_of_all_pools = arena.give_back_empty_slabs_of_all_pools;
    arena.give_back_empty_slabs_of_all_pools = &give_back_empty_slabs_then_free_array_while_arena_locked<R>;
    void* const p = r.allocate_array<16>(bytes);
    arena.give_back_empty_slabs_of_all_pools = original_give_back_empty_slabs_of_all_pools;
    r.deallocate_array<16>(p, bytes);
}

void test_decommit_pass_started_by_extents_freed_while_recommitting()
{
    constexpr u32 bytes = 1 << 20;
    constexpr slab::tunables settings{.arena_reservation_bytes = 64 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = bytes,
                                      .decommit_delay_in_passes = 1};
    using R = slab::memory_resource<tag_decommit_pass_started_by_extents_freed_while_recommitting, settings>;
    R r;
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    void* const decommitted = r.allocate_array<16>(bytes);
    void* const pending = r.allocate_array<16>(bytes);
    r.deallocate_array<16>(decommitted, bytes);
    r.release_unused_memory();
    // The array stays on the pending list with the lock bit clear, so the next lock_arena() takes the list as if
    // the array was freed during that hold.
    atomic_fetch_or(&arena.lock_and_first_pending_extent, arena_lock_bit, memory_order::acquire);
    r.deallocate_array<16>(pending, bytes);
    atomic_fetch_and(&arena.lock_and_first_pending_extent, ~arena_lock_bit, memory_order::release);
    void* const p = r.allocate_array<16>(bytes / 2);
    fm_assert(p == decommitted);
    fm_assert(arena.net_bytes_freed_since_decommitting == 0);
    r.deallocate_array<16>(p, bytes / 2);
}

// The reservation holds one slab of the pool of 512 KiB buffers, which has two of them.
constexpr slab::tunables one_slab_tunables{.arena_reservation_bytes = 1 << 20, .max_slab_bytes = 1 << 20,
                                           .max_first_slab_bytes = 1 << 20, .max_array_extent_bytes = 1 << 20,
                                           .bytes_until_superpages = slab::tunables::no_superpages,
                                           .thread_model = multi_threaded,
                                           .buffer_source = slab::buffer_source::slabs};

// Frees p, a buffer of slab 0 while the slab is off the list, as deallocate() does. Calls f after setting
// needs_merge, before listing the slab.
template<typename F>
void free_calling_before_listing_slab_0(slab::detail::pool_state<multi_threaded>& s, char* p, u32 bytes, F&& f)
{
    auto& d = static_cast<slab::detail::slab_deallocation_bitmap<1>*>(s.deallocation_bitmaps)[0];
    const u32 i = (u32)(((usize)(p - s.arena_base) - (usize)d.first_buffer_offset * 16) / bytes);
    slab::detail::poison_memory_region(p, bytes);
    atomic_fetch_or(&d.words[0], u64{1} << i, memory_order::acq_rel);
    atomic_fetch_add(&d.num_deallocations, 1u, memory_order::seq_cst);
    atomic_fetch_add(&s.num_slab_pushes_in_progress, 1u, memory_order::relaxed);
    fm_assert(!atomic_exchange(&d.needs_merge, u8{1}, memory_order::acq_rel));
    f();
    u32 word = atomic_load(&s.lock_and_first_slab_to_merge, memory_order::relaxed);
    do
        d.next_slab_to_merge = word & slab::detail::no_slab_to_merge;
    while (!atomic_compare_exchange_weak(&s.lock_and_first_slab_to_merge, word,
                                         word & ~slab::detail::no_slab_to_merge, memory_order::acq_rel));
    atomic_fetch_sub(&s.num_slab_pushes_in_progress, 1u, memory_order::release);
}

// Another thread's free of p[0] has set its bit and not yet counted, when p[1]'s free sees a nonzero word.
void test_free_into_slab_with_unfinished_free()
{
    using R = slab::memory_resource<tag_free_into_slab_with_unfinished_free, one_slab_tunables>;
    constexpr u32 bytes = 512 << 10;
    constexpr auto& P = R::template pool_constants<bytes, 16>;
    static_assert(P.max_slabs == 1 && P.num_buffers_in_first_slab == 2);
    R r;
    char* const p[2] = {static_cast<char*>(r.allocate<bytes, 16>()), static_cast<char*>(r.allocate<bytes, 16>())};
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.template pool_state<bytes, 16>());
    auto& d = static_cast<slab::detail::slab_deallocation_bitmap<1>*>(s.deallocation_bitmaps)[0];
    const u32 i = (u32)(((usize)(p[0] - s.arena_base) - (usize)d.first_buffer_offset * 16) / bytes);
    slab::detail::poison_memory_region(p[0], bytes);
    atomic_fetch_or(&d.words[0], u64{1} << i, memory_order::acq_rel);
    r.deallocate<bytes, 16>(p[1]);
    void* const q = r.allocate<bytes, 16>();
    atomic_fetch_add(&d.num_deallocations, 1u, memory_order::seq_cst);
    slab::detail::push_slab_to_merge<1>(P, s, 0, false);
    r.deallocate<bytes, 16>(q);
    fm_assert((r.num_allocated_buffers<bytes, 16>() == 0));
}

// A free of p[0] has set needs_merge and not yet listed the slab, when p[1]'s free finds it set.
void test_free_into_slab_with_unfinished_push()
{
    using R = slab::memory_resource<tag_free_into_slab_with_unfinished_push, one_slab_tunables>;
    constexpr u32 bytes = 512 << 10;
    R r;
    char* const p[2] = {static_cast<char*>(r.allocate<bytes, 16>()), static_cast<char*>(r.allocate<bytes, 16>())};
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.template pool_state<bytes, 16>());
    void* q = nullptr;
    free_calling_before_listing_slab_0(s, p[0], bytes, [&] {
        r.deallocate<bytes, 16>(p[1]);
        q = r.allocate<bytes, 16>();
    });
    r.deallocate<bytes, 16>(q);
    fm_assert((r.num_allocated_buffers<bytes, 16>() == 0));
}

// A free of p[0] has set needs_merge and not yet listed the slab, when an array allocation finds the reservation
// used up.
void test_full_reservation_reclaiming_slab_with_unfinished_push()
{
    using R = slab::memory_resource<tag_full_reservation_reclaiming_slab_with_unfinished_push, one_slab_tunables>;
    constexpr u32 bytes = 512 << 10;
    R r;
    char* const p[2] = {static_cast<char*>(r.allocate<bytes, 16>()), static_cast<char*>(r.allocate<bytes, 16>())};
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.template pool_state<bytes, 16>());
    void* q = nullptr;
    free_calling_before_listing_slab_0(s, p[0], bytes, [&] {
        r.deallocate<bytes, 16>(p[1]);
        q = r.allocate_array<16>(1 << 20);
    });
    fm_assert((r.num_committed_slabs<bytes, 16>() == 0));
    r.deallocate_array<16>(q, 1 << 20);
}

constexpr slab::tunables two_buffer_slab_tunables{.max_slab_bytes = 8 << 10, .max_first_slab_bytes = 8 << 10,
                                                  .thread_model = multi_threaded,
                                                  .buffer_source = slab::buffer_source::slabs};

// Returns the pool after p[0] and p[1] fill slab 0, and slab 1 is kept empty after holding p[2] and p[3].
template<typename R, u32 Bytes>
slab::detail::pool_state<multi_threaded>& allocate_slabs_with_kept_slab_1(R& r, char* (&p)[4])
{
    static_assert(R::template pool_constants<Bytes, 16>.num_buffers_in_first_slab == 2 &&
                  R::template pool_constants<Bytes, 16>.num_buffers_per_slab == 2);
    for (char*& x : p)
        x = static_cast<char*>(r.template allocate<Bytes, 16>());
    r.template deallocate<Bytes, 16>(p[2]);
    r.template deallocate<Bytes, 16>(p[3]);
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.template pool_state<Bytes, 16>());
    fm_assert(s.num_slabs_created == 2 && s.kept_empty_slab == 1);
    return s;
}

// p[1]'s free empties slab 0 while p[0]'s free has set needs_merge and not yet listed the slab.
void test_slab_emptied_with_unfinished_push()
{
    using R = slab::memory_resource<tag_slab_emptied_with_unfinished_push, two_buffer_slab_tunables>;
    constexpr u32 bytes = 4096;
    R r;
    char* p[4];
    auto& s = allocate_slabs_with_kept_slab_1<R, bytes>(r, p);
    free_calling_before_listing_slab_0(s, p[0], bytes, [&] { r.deallocate<bytes, 16>(p[1]); });
    fm_assert(s.num_given_back_slabs == 1);
    fm_assert((r.num_allocated_buffers<bytes, 16>() == 0));
}

// As above, under the pool's lock. The thread holding it merges before p[0]'s free lists the slab.
void test_slab_emptied_while_locked_with_unfinished_push()
{
    using R = slab::memory_resource<tag_slab_emptied_while_locked_with_unfinished_push, two_buffer_slab_tunables>;
    constexpr u32 bytes = 4096;
    constexpr auto& P = R::template pool_constants<bytes, 16>;
    R r;
    char* p[4];
    auto& s = allocate_slabs_with_kept_slab_1<R, bytes>(r, p);
    slab::detail::lock_pool(s);
    free_calling_before_listing_slab_0(s, p[0], bytes, [&] {
        r.deallocate<bytes, 16>(p[1]);
        slab::detail::merge_deallocated_bits<1>(P, s);
    });
    slab::detail::unlock_pool(P, s);
    fm_assert(s.num_given_back_slabs == 1);
    fm_assert((r.num_allocated_buffers<bytes, 16>() == 0));
}

template<typename R>
void free_array_then_give_back_empty_slabs(void* resource) noexcept
{
    run_threads<1>([resource](u32) {
        static_cast<R*>(resource)->template deallocate_array<16>(array_freed_during_give_back,
                                                                 array_freed_during_give_back_bytes);
    });
    original_give_back_empty_slabs(resource);
}

// Another thread frees the array while allocate_extent() runs arena::give_back_empty_slabs.
template<slab::thread_model Model>
void test_array_freed_during_give_back()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<tag_array_freed_during_give_back, tunables>;
    constexpr u32 bytes = array_freed_during_give_back_bytes;
    R r;
    void* const object = r.template allocate<64, 8>();
    array_freed_during_give_back = r.template allocate_array<16>(bytes);
    r.template deallocate<64, 8>(object);
    fm_assert(r.template num_allocated_buffers<64, 8>() == 0);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs = arena.give_back_empty_slabs;
    arena.give_back_empty_slabs = &free_array_then_give_back_empty_slabs<R>;
    const u32 bump_offset = arena.bump_offset;
    char* const p = static_cast<char*>(r.template allocate_array<16>(bytes));
    arena.give_back_empty_slabs = original_give_back_empty_slabs;
    fm_assert(arena.bump_offset == bump_offset);
    write_pattern(p, bytes, 1);
    fm_assert(has_pattern(p, bytes, 1));
    r.template deallocate_array<16>(p, bytes);
}

#ifndef FM_NO_DEBUG3
constexpr u32 array_bytes_during_decommit = 64 << 10;
char* arrays_during_decommit[3] = {};
char* array_allocated_during_decommit = nullptr;
bool is_decommit_test_hook_called = false;

template<typename R>
void free_and_allocate_arrays_during_decommit(void* resource) noexcept
{
    if (is_decommit_test_hook_called)
        return;
    is_decommit_test_hook_called = true;
    constexpr u32 bytes = array_bytes_during_decommit;
    u8 is_done = 0;
    std::thread t{[resource, &is_done] {
        auto& r = *static_cast<R*>(resource);
        r.template deallocate_array<16>(arrays_during_decommit[0], bytes);
        r.template deallocate_array<16>(arrays_during_decommit[2], bytes);
        array_allocated_during_decommit = static_cast<char*>(r.template allocate_array<16>(2 * bytes));
        atomic_store(&is_done, u8{1}, memory_order::release);
    }};
    // The thread can't allocate while the decommit pass holds the arena's lock.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
    while (!atomic_load(&is_done, memory_order::acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    fm_assert(atomic_load(&is_done, memory_order::acquire));
    t.join();
}

// Another thread frees the arrays on either side of the one a decommit pass holds, then allocates.
void test_arrays_freed_and_allocated_during_decommit()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_arrays_freed_and_allocated_during_decommit, settings>;
    constexpr u32 bytes = array_bytes_during_decommit;
    R r;
    char** const a = arrays_during_decommit;
    for (u32 i = 0; i < 3; i++)
        a[i] = static_cast<char*>(r.allocate_array<16>(bytes));
    // Keeps allocate_extent() from extending the third array's extent once it's free.
    void* const last = r.allocate_array<16>(bytes);
    fm_assert(a[1] == a[0] + bytes && a[2] == a[1] + bytes);
    r.deallocate_array<16>(a[1], bytes);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    arena.decommit_test_hook = &free_and_allocate_arrays_during_decommit<R>;
    is_decommit_test_hook_called = false;
    r.release_unused_memory();
    arena.decommit_test_hook = nullptr;
    fm_assert(is_decommit_test_hook_called);
    char* const p = array_allocated_during_decommit;
    fm_assert(p + 2 * bytes <= a[1] || p >= a[1] + bytes);
    char* const q = static_cast<char*>(r.allocate_array<16>(3 * bytes));
    fm_assert(q == a[0]);
    write_pattern(q, 3 * bytes, 1);
    write_pattern(p, 2 * bytes, 2);
    fm_assert(has_pattern(q, 3 * bytes, 1));
    fm_assert(has_pattern(p, 2 * bytes, 2));
    r.deallocate_array<16>(q, 3 * bytes);
    r.deallocate_array<16>(p, 2 * bytes);
    r.deallocate_array<16>(last, bytes);
    r.release_unused_memory();
}

char* array_freed_during_decommit = nullptr;

template<typename R>
void free_array_and_release_memory_during_decommit(void* resource) noexcept
{
    if (is_decommit_test_hook_called)
        return;
    is_decommit_test_hook_called = true;
    auto& r = *static_cast<R*>(resource);
    r.template deallocate_array<16>(array_freed_during_decommit, array_bytes_during_decommit);
    r.release_unused_memory();
}

// Another release_unused_memory() decommits the free extent next to the one a decommit pass holds.
void test_adjacent_extents_decommitted_concurrently()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_adjacent_extents_decommitted_concurrently, settings>;
    constexpr u32 bytes = array_bytes_during_decommit;
    R r;
    char* const p = static_cast<char*>(r.allocate_array<16>(bytes));
    array_freed_during_decommit = static_cast<char*>(r.allocate_array<16>(bytes));
    fm_assert(array_freed_during_decommit == p + bytes);
    r.deallocate_array<16>(p, bytes);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    arena.decommit_test_hook = &free_array_and_release_memory_during_decommit<R>;
    is_decommit_test_hook_called = false;
    r.release_unused_memory();
    arena.decommit_test_hook = nullptr;
    fm_assert(is_decommit_test_hook_called);
    // The pages at the old boundary between the two extents are still committed.
    const u64 num_extents_decommitted = arena.num_extents_decommitted;
    r.release_unused_memory();
    fm_assert(arena.num_extents_decommitted == num_extents_decommitted + 1);
}

std::thread thread_releasing_unused_memory;
u8 is_unused_memory_released = 0;

template<typename R>
void release_unused_memory_on_another_thread(void* resource) noexcept
{
    if (is_decommit_test_hook_called)
        return;
    is_decommit_test_hook_called = true;
    thread_releasing_unused_memory = std::thread{[resource] {
        static_cast<R*>(resource)->release_unused_memory();
        atomic_store(&is_unused_memory_released, u8{1}, memory_order::release);
    }};
    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    fm_assert(!atomic_load(&is_unused_memory_released, memory_order::acquire));
}

// release_unused_memory() waits until another thread's automatic decommitting puts its extents back on the lists.
void test_unused_memory_released_during_automatic_decommitting()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 16 << 20,
                                      .max_array_extent_bytes = 4 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = 1 << 20,
                                      .decommit_delay_in_passes = 1,
                                      .is_free_extent_decommitted_lazily = true};
    using R = slab::memory_resource<tag_unused_memory_released_during_automatic_decommitting, settings>;
    constexpr u32 bytes = 2 << 20;
    R r;
    void* arrays[4];
    for (void*& p : arrays)
        p = r.allocate_array<16>(bytes);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    // Automatic decommitting runs now and skips arrays[0], which it takes on its next run.
    r.deallocate_array<16>(arrays[0], bytes);
    fm_assert(arena.num_extents_decommitted == 0);
    arena.decommit_test_hook = &release_unused_memory_on_another_thread<R>;
    is_decommit_test_hook_called = false;
    is_unused_memory_released = 0;
    r.deallocate_array<16>(arrays[2], bytes);
    thread_releasing_unused_memory.join();
    arena.decommit_test_hook = nullptr;
    fm_assert(is_decommit_test_hook_called);
    // release_unused_memory() took arrays[2], and arrays[0] too if automatic decommitting decommitted it lazily.
    fm_assert(arena.num_extents_decommitted == (virtual_memory::is_lazy_decommit_supported() ? 3 : 2));
    r.deallocate_array<16>(arrays[1], bytes);
    r.deallocate_array<16>(arrays[3], bytes);
}

const u32* lock_word_of_pool_giving_back_slabs = nullptr;
bool is_pool_locked_during_decommit = false;

void record_pool_lock_during_decommit(void*) noexcept
{
    is_decommit_test_hook_called = true;
    if (atomic_load(lock_word_of_pool_giving_back_slabs, memory_order::relaxed) & slab::detail::pool_lock_bit)
        is_pool_locked_during_decommit = true;
}

// Frees that give back slabs decommit free extents with the pool's lock released.
void test_slabs_given_back_decommitted_with_pool_unlocked()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = 1 << 20,
                                      .decommit_delay_in_passes = 1};
    using R = slab::memory_resource<tag_slabs_given_back_decommitted_with_pool_unlocked, tunables>;
    constexpr u32 num_full_slabs = 40, max_buffers = 4096;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    char* buffers[max_buffers];
    u32 n = 0;
    while (a.num_committed_slabs() <= num_full_slabs)
    {
        fm_assert(n < max_buffers);
        buffers[n++] = allocate_bytes(a);
    }
    lock_word_of_pool_giving_back_slabs =
        &r.template pool_state<1024, 1, test_object<1024>>()->lock_and_first_slab_to_merge;
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    arena.decommit_test_hook = &record_pool_lock_during_decommit;
    is_decommit_test_hook_called = false;
    is_pool_locked_during_decommit = false;
    for (u32 i = 0; i < n; i++)
        a.deallocate(buffers[i]);
    arena.decommit_test_hook = nullptr;
    fm_assert(is_decommit_test_hook_called && !is_pool_locked_during_decommit);
    fm_assert(a.num_committed_slabs() == 1);
}
#endif

void* buffer_freed_after_give_back = nullptr;

template<typename R>
void give_back_empty_slabs_then_free_buffer(void* resource) noexcept
{
    original_give_back_empty_slabs(resource);
    run_threads<1>([resource](u32) {
        static_cast<R*>(resource)->template deallocate<2048, 1, test_object<2048>>(buffer_freed_after_give_back);
    });
}

// Another thread empties a slab after arena::give_back_empty_slabs took the pools off the arena's list.
template<slab::thread_model Model>
void test_slab_emptied_after_give_back()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<tag_slab_emptied_after_give_back, tunables>;
    constexpr u32 num_buffers_per_slab = 64, slab_bytes = 65536;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<2048>, R> b{&r};
    char* p[num_buffers_per_slab];
    for (char*& x : p)
        x = allocate_bytes(a);
    buffer_freed_after_give_back = allocate_bytes(b);
    for (char* x : p)
        a.deallocate(x);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs = arena.give_back_empty_slabs;
    arena.give_back_empty_slabs = &give_back_empty_slabs_then_free_buffer<R>;
    const u32 bump_offset = arena.bump_offset;
    void* const q = r.template allocate_array<16>(slab_bytes);
    arena.give_back_empty_slabs = original_give_back_empty_slabs;
    fm_assert(a.num_committed_slabs() == 0 && b.num_committed_slabs() == 1);
    void* const v = r.template allocate_array<16>(slab_bytes);
    fm_assert(b.num_committed_slabs() == 0 && arena.bump_offset == bump_offset);
    r.template deallocate_array<16>(q, slab_bytes);
    r.template deallocate_array<16>(v, slab_bytes);
}

struct tag_threads_creating_and_reclaiming_slabs;

void* buffer_freed_during_slab_creation = nullptr;

template<typename R, u32 Size>
void free_buffer_then_give_back_empty_slabs(void* resource) noexcept
{
    run_threads<1>([resource](u32) {
        static_cast<R*>(resource)->template deallocate<Size, 1>(buffer_freed_during_slab_creation);
    });
    original_give_back_empty_slabs(resource);
}

template<slab::thread_model Model, bool IsEmptySlabGivenBack, u32 Size>
void test_unused_new_slab_reclaimed()
{
    constexpr slab::tunables settings{.max_slab_bytes = 8 << 10, .max_first_slab_bytes = 8 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<tag_unused_new_slab_reclaimed, settings>;
    R r;
    constexpr u32 num_buffers = R::template pool_constants<Size, 1>.num_buffers_in_first_slab;
    char* p[num_buffers];
    for (char*& x : p)
        x = static_cast<char*>(r.template allocate<Size, 1>());
    // Its emptied slab puts a pool on the arena's list, so allocate_extent() calls give_back_empty_slabs.
    void* const other = r.template allocate<128, 16>();
    r.template deallocate<128, 16>(other);
    buffer_freed_during_slab_creation = p[0];
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs = arena.give_back_empty_slabs;
    arena.give_back_empty_slabs = &free_buffer_then_give_back_empty_slabs<R, Size>;
    p[0] = static_cast<char*>(r.template allocate<Size, 1>());
    arena.give_back_empty_slabs = original_give_back_empty_slabs;
    fm_assert(p[0] == buffer_freed_during_slab_creation);
    for (u32 i = 0; i < num_buffers; i++)
        write_pattern(p[i], Size, 193 + i);
    for (u32 i = 0; i < num_buffers; i++)
    {
        fm_assert(has_pattern(p[i], Size, 193 + i));
        r.template deallocate<Size, 1>(p[i]);
    }
    r.release_unused_memory();
    fm_assert((r.template num_allocated_buffers<Size, 1>() == 0));
    fm_assert((r.template num_committed_slabs<Size, 1>() == 0));
}

void test_threads_creating_and_reclaiming_slabs()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 128 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_threads_creating_and_reclaiming_slabs, tunables>;
    constexpr u32 num_allocating_threads = 4, num_buffers_per_thread = 128;
    constexpr u32 n = num_allocating_threads * num_buffers_per_thread;
    R r;
    const slab::allocator<test_object<40960>, R> a{&r};
    Array<char*> old_buffers{NoInit, n}, new_buffers{NoInit, n};
    run_threads<num_allocating_threads>([&](u32 t) {
        for (u32 i = t * num_buffers_per_thread; i < (t + 1) * num_buffers_per_thread; i++)
        {
            old_buffers[i] = allocate_bytes(a);
            write_pattern(old_buffers[i], 40960, i);
        }
    });
    run_threads<2 * num_allocating_threads>([&](u32 t) {
        const u32 from = (t % num_allocating_threads) * num_buffers_per_thread;
        for (u32 i = from; i < from + num_buffers_per_thread; i++)
            if (t < num_allocating_threads)
            {
                new_buffers[i] = allocate_bytes(a);
                write_pattern(new_buffers[i], 40960, n + i);
            }
            else
            {
                fm_assert(has_pattern(old_buffers[i], 40960, i));
                a.deallocate(old_buffers[i]);
            }
    });
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(has_pattern(new_buffers[i], 40960, n + i));
        a.deallocate(new_buffers[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_concurrent_reclamation()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 128 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_concurrent_reclamation, tunables>;
    constexpr u32 num_allocating_threads = 2, num_buffers_per_thread = 97, num_trimming_threads = 2;
    constexpr u32 object_bytes = 40960, small_bytes = 64, array_bytes = 65584;
    struct test_buffers
    {
        char* object;
        char* small;
        char* array;
        u32 serial;
    };
    R r;
    auto allocate_buffers = [&](u32 serial) {
        test_buffers b{static_cast<char*>(r.allocate<object_bytes, 16>()),
                       static_cast<char*>(r.allocate<small_bytes, 16>()),
                       static_cast<char*>(r.allocate_array<4096>(array_bytes)), serial};
        write_pattern(b.object, object_bytes, serial);
        write_pattern(b.small, small_bytes, serial + 17);
        write_pattern(b.array, array_bytes, serial + 37);
        return b;
    };
    auto check_buffers = [](const test_buffers& b) {
        fm_assert(has_pattern(b.object, object_bytes, b.serial));
        fm_assert(has_pattern(b.small, small_bytes, b.serial + 17));
        fm_assert(has_pattern(b.array, array_bytes, b.serial + 37));
    };
    auto deallocate_buffers = [&](const test_buffers& b) {
        check_buffers(b);
        r.deallocate<object_bytes, 16>(b.object);
        r.deallocate<small_bytes, 16>(b.small);
        r.deallocate_array<4096>(b.array, array_bytes);
    };
    const std::array retained_buffers{allocate_buffers(1009), allocate_buffers(2003)};
    std::array<test_buffers, num_allocating_threads * num_buffers_per_thread> old_buffers, new_buffers;
    for (u32 i = 0; i < old_buffers.size(); i++)
        old_buffers[i] = allocate_buffers(i);
    for (u32 round = 0; round < 3; round++)
    {
        std::latch first_half_done{2 * num_allocating_threads + num_trimming_threads};
        run_threads<2 * num_allocating_threads + num_trimming_threads>([&](u32 t) {
            for (u32 half = 0; half < 2; half++)
            {
                if (t < 2 * num_allocating_threads)
                {
                    const u32 first = (t % num_allocating_threads) * num_buffers_per_thread;
                    const u32 from = first + (half ? num_buffers_per_thread / 2 : 0);
                    const u32 to = first + (half ? num_buffers_per_thread : num_buffers_per_thread / 2);
                    for (u32 i = from; i < to; i++)
                        if (t < num_allocating_threads)
                            new_buffers[i] = allocate_buffers((round + 1) * (u32)old_buffers.size() + i);
                        else
                            deallocate_buffers(old_buffers[i]);
                }
                else
                    for (u32 i = 0; i < 16; i++)
                    {
                        r.release_unused_memory();
                        for (const auto& b : retained_buffers)
                            check_buffers(b);
                        std::this_thread::yield();
                    }
                if (!half)
                    first_half_done.arrive_and_wait();
            }
        });
        for (const auto& b : retained_buffers)
            check_buffers(b);
        for (const auto& b : new_buffers)
            check_buffers(b);
        old_buffers = new_buffers;
    }
    for (const auto& b : old_buffers)
        deallocate_buffers(b);
    r.release_unused_memory();
    for (const auto& b : retained_buffers)
        check_buffers(b);
    for (u32 i = 0; i < old_buffers.size(); i++)
        old_buffers[i] = allocate_buffers(3001 + i);
    for (const auto& b : old_buffers)
        deallocate_buffers(b);
    for (const auto& b : retained_buffers)
        deallocate_buffers(b);
    r.release_unused_memory();
    fm_assert(r.num_allocated_buffers<object_bytes, 16>() == 0);
    fm_assert(r.num_allocated_buffers<small_bytes, 16>() == 0);
}

template<slab::thread_model Model, u32 Align, bool HasFreeLastExtent = false>
void test_fitting_free_extents_at_capacity()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20, .max_slab_bytes = 8192,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_fitting_free_extents_at_capacity, settings>;
    for (u32 bytes : std::array{32800u, 65568u})
        for (bool is_deallocation_order_reversed : std::array{false, true})
        {
            R r;
            // Both freed sizes share a size class. The third array starts at an 8192-byte boundary.
            constexpr u32 tail_bytes = 16384;
            std::array<u32, HasFreeLastExtent ? 5 : 4> sizes = {
                bytes - 16, 40944, bytes,
                (u32)settings.arena_reservation_bytes - 2 * bytes - 40928 -
                    (HasFreeLastExtent ? tail_bytes : 0),
            };
            if constexpr (HasFreeLastExtent)
                sizes[4] = tail_bytes;
            char* p[std::size(sizes)];
            for (u32 i = 0; i < std::size(p); i++)
            {
                p[i] = static_cast<char*>(r.template allocate_array<16>(sizes[i]));
                write_pattern(p[i], sizes[i], 193 + i);
            }
            if (is_deallocation_order_reversed)
            {
                r.template deallocate_array<16>(p[2], sizes[2]);
                r.template deallocate_array<16>(p[0], sizes[0]);
            }
            else
            {
                r.template deallocate_array<16>(p[0], sizes[0]);
                r.template deallocate_array<16>(p[2], sizes[2]);
            }
            if constexpr (HasFreeLastExtent)
                r.template deallocate_array<16>(p[4], sizes[4]);
            r.release_unused_memory();
            char* const q = static_cast<char*>(r.template allocate_array<Align>(bytes));
            fm_assert((uptr)q % Align == 0);
            write_pattern(q, bytes, 1009);
            if constexpr (HasFreeLastExtent)
            {
                p[0] = static_cast<char*>(r.template allocate_array<16>(sizes[0]));
                p[4] = static_cast<char*>(r.template allocate_array<16>(sizes[4]));
                write_pattern(p[0], sizes[0], 193);
                write_pattern(p[4], sizes[4], 197);
                fm_assert(r.arena().free_extent_bytes == 0);
            }
            for (u32 i : std::array{1u, 3u})
            {
                fm_assert(has_pattern(p[i], sizes[i], 193 + i));
                r.template deallocate_array<16>(p[i], sizes[i]);
            }
            fm_assert(has_pattern(q, bytes, 1009));
            r.template deallocate_array<Align>(q, bytes);
            if constexpr (HasFreeLastExtent)
                for (u32 i : std::array{0u, 4u})
                {
                    fm_assert(has_pattern(p[i], sizes[i], 193 + i));
                    r.template deallocate_array<16>(p[i], sizes[i]);
                }
            r.release_unused_memory();
        }
}

template<u32... I>
void test_pools_per_type_created_by_threads(std::integer_sequence<u32, I...>)
{
    using R = slab::memory_resource<tag_pools_per_type_created_by_threads, with_pool_per_type(multi_threaded)>;
    constexpr u32 num_threads = 4, num_types = sizeof...(I), num_objects_per_thread_and_type = 61;
    constexpr u32 num_objects_per_type = num_threads * num_objects_per_thread_and_type;
    R r;
    const std::tuple a{slab::allocator<distinct_16_byte_object<I>, R>{&r}...};
    Array<void*> p{NoInit, num_types * num_objects_per_type};
    auto object_at = [&](u32 t, u32 i, u32 k) -> void*& {
        return p[(t * num_types + i) * num_objects_per_thread_and_type + k];
    };
    run_threads<num_threads>([&](u32 t) {
        for (u32 k = 0; k < num_objects_per_thread_and_type; k++)
            for (u32 j = 0; j < num_types; j++)
                ((I == (j + t) % num_types
                  ? (void)(object_at(t, I, k) = std::get<I>(a).allocate())
                  : (void)0), ...);
    });
    fm_assert(((std::get<I>(a).num_allocated_buffers() == num_objects_per_type) && ...));
    for (u32 t = 0; t < num_threads; t++)
        for (u32 k = 0; k < num_objects_per_thread_and_type; k++)
            (std::get<I>(a).deallocate(object_at(t, I, k)), ...);
    fm_assert(((std::get<I>(a).num_allocated_buffers() == 0) && ...));
}

constexpr slab::tunables with_2_mib_slab_limit(slab::thread_model model, slab::buffer_source source)
{
    auto tunables = with_pool_per_type(model, source);
    tunables.max_slab_bytes = 2 << 20;
    return tunables;
}

const std::array<u32, 6>& sparse_pool_type_indexes()
{
    static const std::array<u32, 6> indexes = [] {
        using R = slab::memory_resource<tag_sparse_pool_pointers,
                                        with_2_mib_slab_limit(single_threaded, slab::buffer_source::slabs)>;
        constexpr u32 num_pool_pointers_per_page = 4096 / sizeof(uptr);
        auto assign_index = []<u32 K>() {
            using T = sparse_pool_object<K>;
            return slab::detail::find_or_assign_pool_per_type_index(slab::detail::pool_per_type_index<T>, name_of<T>);
        };
        std::array<u32, 6> ret;
        ret[0] = assign_index.template operator()<0>();
        for (u32 n = 0; n < 2 * num_pool_pointers_per_page; n++)
        {
            u32 unused = (u32)-1;
            slab::detail::find_or_assign_pool_per_type_index(unused, {});
        }
        ret[1] = assign_index.template operator()<1>();
        for (u32 n = 0; n < num_pool_pointers_per_page; n++)
        {
            u32 unused = (u32)-1;
            const u32 i = slab::detail::find_or_assign_pool_per_type_index(unused, {});
            if ((R::num_size_classes + i + 2) % num_pool_pointers_per_page == 0)
                break;
        }
        ret[2] = assign_index.template operator()<2>();
        ret[3] = assign_index.template operator()<3>();
        ret[4] = assign_index.template operator()<4>();
        ret[5] = assign_index.template operator()<5>();
        return ret;
    }();
    return indexes;
}

template<slab::thread_model Model, slab::buffer_source Source, u32... I>
void test_sparse_pool_pointers(std::integer_sequence<u32, I...>)
{
    using R = slab::memory_resource<tag_sparse_pool_pointers, with_2_mib_slab_limit(Model, Source)>;
    const auto& indexes = sparse_pool_type_indexes();
    fm_assert(indexes[2] + 1 == indexes[3] && indexes[3] + 1 == indexes[4] && indexes[4] + 1 == indexes[5]);
    fm_assert((R::num_size_classes + indexes[3]) % (4096 / sizeof(uptr)) == 0);
    for (u32 round = 0; round < 3; round++)
    {
        R r;
        const std::tuple a{slab::allocator<sparse_pool_object<I>, R>{&r}...};
        char* p[sizeof...(I)] = {};
        fm_assert(((std::get<I>(a).num_allocated_buffers() == 0) && ...));
        auto allocate_object = [&]<u32 K>() {
            p[K] = static_cast<char*>(std::get<K>(a).allocate());
            write_pattern(p[K], 16, 193 + K + round * 17);
        };
        auto check_absent_pools = [&] {
            fm_assert(std::get<0>(a).num_allocated_buffers() == 0);
            fm_assert(std::get<1>(a).num_allocated_buffers() == 0);
        };
        if constexpr (Model == multi_threaded)
            run_threads<5>([&](u32 t) {
                if (t < 4)
                    ((I == t + 2 ? (void)allocate_object.template operator()<I>() : (void)0), ...);
                else
                    for (u32 n = 0; n < 31; n++)
                    {
                        check_absent_pools();
                        r.release_unused_memory();
                    }
            });
        else
            ((I >= 2 ? (void)allocate_object.template operator()<I>() : (void)0), ...);
        check_absent_pools();
        allocate_object.template operator()<0>();
        char* const untyped = static_cast<char*>(r.template allocate<32768, 8192>());
        write_pattern(untyped, 32768, 1009 + round);
        r.release_unused_memory();
        for (u32 i = 0; i < std::size(p); i++)
            if (i != 1)
            {
                fm_assert(has_pattern(p[i], 16, 193 + i + round * 17));
                for (u32 j = 0; j < i; j++)
                    if (j != 1)
                        fm_assert(p[i] != p[j]);
            }
        auto deallocate_object = [&]<u32 K>() {
            if constexpr (K != 1)
                std::get<K>(a).deallocate(p[K]);
        };
        if constexpr (Model == single_threaded)
            (deallocate_object.template operator()<I>(), ...);
        else
            run_threads<sizeof...(I)>([&](u32 t) {
                ((I == t ? (void)deallocate_object.template operator()<I>() : (void)0), ...);
            });
        fm_assert(has_pattern(untyped, 32768, 1009 + round));
        r.template deallocate<32768, 8192>(untyped);
        r.release_unused_memory();
        fm_assert(((std::get<I>(a).num_allocated_buffers() == 0) && ...));
        if constexpr (Source == slab::buffer_source::slabs)
            fm_assert(((std::get<I>(a).num_committed_slabs() == 0) && ...));
        (allocate_object.template operator()<I>(), ...);
        for (u32 i = 0; i < std::size(p); i++)
            fm_assert(has_pattern(p[i], 16, 193 + i + round * 17));
        (std::get<I>(a).deallocate(p[I]), ...);
    }
}

template<slab::thread_model Model>
void test_large_array_deallocated_during_first_slab_creation()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                       .max_slab_bytes = 8192, .max_first_slab_bytes = 8192,
                                       .max_array_extent_bytes = 8192,
                                       .bytes_until_superpages = slab::tunables::no_superpages,
                                       .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_large_array_deallocated_during_first_slab_creation, settings>;
    for (u32 round = 0; round < 127; round++)
    {
        R r;
        void* const p = r.template allocate_array<16>(16384);
        void* q = nullptr;
        run_threads<2>([&](u32 t) {
            if (t == 0)
                q = r.template allocate<16, 16>();
            else
                r.template deallocate_array<16>(p, 16384);
        });
        r.template deallocate<16, 16>(q);
        fm_assert(r.num_allocated_large_buffers() == 0);
        fm_assert((r.template num_allocated_buffers<16, 16>() == 0));
    }
}

void test_pool_per_type_indexes_assigned_by_racing_threads()
{
    constexpr u32 num_racing_threads = 7, num_types = 256;
    u32 indexes[num_types], indexes_found[num_racing_threads][num_types];
    for (u32& x : indexes)
        x = (u32)-1;
    volatile u32 num_types_released = 1, num_indexes_found = 0;
    run_threads<num_racing_threads + 1>([&](u32 t) {
        if (t == 0)
            for (u32 k = 1; k < num_types; k++)
            {
                while (atomic_load(&num_indexes_found, memory_order::acquire) < k * num_racing_threads)
                    cpu_relax();
                atomic_store(&num_types_released, k + 1, memory_order::release);
            }
        else
            for (u32 k = 0; k < num_types; k++)
            {
                while (atomic_load(&num_types_released, memory_order::acquire) <= k)
                    cpu_relax();
                indexes_found[t - 1][k] = slab::detail::find_or_assign_pool_per_type_index(indexes[k], {});
                atomic_fetch_add(&num_indexes_found, 1u, memory_order::release);
            }
    });
    for (u32 k = 0; k < num_types; k++)
    {
        fm_assert(indexes[k] != (u32)-1);
        for (u32 j = 0; j < k; j++)
            fm_assert(indexes[j] != indexes[k]);
        for (u32 t = 0; t < num_racing_threads; t++)
            fm_assert(indexes_found[t][k] == indexes[k]);
    }
}

template<slab::thread_model Model, u32 Size, bool IsEmptySlabGivenBack>
void test_concurrent_maintenance()
{
    constexpr slab::tunables settings{.bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<tag_concurrent_maintenance, settings>;
    constexpr u32 n = 16384, num_deallocating_threads = 4;
    for (u32 round = 0; round < 7; round++)
    {
        R r;
        Array<void*> p{NoInit, n};
        for (void*& x : p)
            x = r.template allocate<Size, 16>();
        run_threads<8>([&](u32 t) {
            if (t < num_deallocating_threads)
                for (u32 i = t; i < n; i += num_deallocating_threads)
                    r.template deallocate<Size, 16>(p[i]);
            else
                for (u32 i = 0; i < 127; i++)
                    if (t < 6)
                        r.release_unused_memory();
                    else if (t == 6)
                        fm_assert((r.template num_allocated_buffers<Size, 16>() <= n));
                    else
                        fm_assert((r.template num_committed_slabs<Size, 16>() <= n));
        });
        fm_assert((r.template num_allocated_buffers<Size, 16>() == 0));
        r.release_unused_memory();
        fm_assert((r.template num_committed_slabs<Size, 16>() == 0));
    }
}

template<u32 Bytes, typename R>
void touch_buffers_of_new_slabs(R& r, u32 num_bytes, u32 thread)
{
    const slab::allocator<test_object<Bytes>, R> a{&r};
    const u32 n = num_bytes / Bytes;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        p[i][0] = (char)(i + thread);
        p[i][Bytes - 1] = (char)(i * 3 + thread);
    }
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(p[i][0] == (char)(i + thread) && p[i][Bytes - 1] == (char)(i * 3 + thread));
        a.deallocate(p[i]);
    }
}

void test_threads_creating_slabs_past_bytes_until_superpages()
{
    using R = slab::memory_resource<tag_threads_creating_slabs_past_bytes_until_superpages,
                                   without_guard_pages(multi_threaded)>;
    constexpr u32 num_threads = 4, superpage_bytes = 2 << 20, bytes_per_thread = 8 << 20;
    for (u32 round = 0; round < 4; round++)
    {
        R r;
        run_threads<num_threads>([&](u32 t) {
            if (t == 0)
                touch_buffers_of_new_slabs<4096>(r, bytes_per_thread, t);
            else if (t == 1)
                touch_buffers_of_new_slabs<4112>(r, bytes_per_thread, t);
            else if (t == 2)
                touch_buffers_of_new_slabs<4128>(r, bytes_per_thread, t);
            else
                touch_buffers_of_new_slabs<4144>(r, bytes_per_thread, t);
        });
        const slab::detail::arena& arena = r.arena();
        const u64 end = (u64)arena.bump_offset * 16;
        fm_assert(arena.num_committed_superpages == arena.num_superpage_commits_started);
        if (arena.bytes_until_superpages == slab::tunables::no_superpages)
            fm_assert(arena.num_committed_superpages == 0);
        else
            fm_assert(arena.num_committed_superpages ==
                      (end - arena.bytes_until_superpages + superpage_bytes - 1) / superpage_bytes);
    }
}

template<slab::thread_model Model, usize Align>
void test_operator_new_large_buffers()
{
    constexpr slab::tunables tunables{.max_slab_bytes = 8192, .max_array_extent_bytes = 65536,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::operator_new};
    using R = slab::memory_resource<tag_operator_new_large_buffers, tunables>;
    R r;
    char* const small = static_cast<char*>(r.template allocate<37, 1>());
    fm_assert((r.template num_allocated_buffers<37, 1>() == 1));
    fm_assert(r.num_allocated_large_buffers() == 0);
    char* const object = static_cast<char*>(r.template allocate<9001, Align>());
    fm_assert(r.num_allocated_large_buffers() == 1);
    char* const array = static_cast<char*>(r.template allocate_array<Align>(9007));
    fm_assert(r.num_allocated_large_buffers() == 2);
    char* const large = static_cast<char*>(r.template allocate_array<Align>(65553));
    fm_assert(r.num_allocated_large_buffers() == 3);
    constexpr usize alignment = Align < 16 ? 16 : Align;
    fm_assert((uptr)object % alignment == 0 && (uptr)array % alignment == 0 && (uptr)large % alignment == 0);
    write_pattern(small, 37, 193);
    write_pattern(object, 9001, 197);
    write_pattern(array, 9007, 199);
    write_pattern(large, 65553, 211);
    r.release_unused_memory();
    fm_assert(r.num_allocated_large_buffers() == 3 && !r.arena().base);
    fm_assert(has_pattern(small, 37, 193) && has_pattern(object, 9001, 197));
    fm_assert(has_pattern(array, 9007, 199) && has_pattern(large, 65553, 211));
    auto deallocate = [&](u32 i) {
        if (i == 0)
            r.template deallocate<9001, Align>(object);
        else if (i == 1)
            r.template deallocate_array<Align>(array, 9007);
        else
            r.template deallocate_array<Align>(large, 65553);
    };
    if constexpr (Model == single_threaded)
        for (u32 i = 0; i < 3; i++)
        {
            deallocate(i);
            fm_assert(r.num_allocated_large_buffers() == 2 - i);
        }
    else
        run_threads<3>(deallocate);
    fm_assert(r.num_allocated_large_buffers() == 0);
    fm_assert((r.template num_allocated_buffers<37, 1>() == 1));
    r.template deallocate<37, 1>(small);
    fm_assert((r.template num_allocated_buffers<37, 1>() == 0));
}

template<slab::thread_model Model>
void test_two_threads_allocating_at_once()
{
    using R = slab::memory_resource<tag_two_threads_allocating_at_once, without_guard_pages(Model)>;
    R r;
    // A fixed number of allocations can all end before the other thread starts.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
    run_threads<2>([&](u32) {
        while (std::chrono::steady_clock::now() < deadline)
            r.template deallocate<16, 16>(r.template allocate<16, 16>());
    });
}

} // namespace

void Test::test_slab_two_threads_allocating_single_threaded()
{
    test_two_threads_allocating_at_once<single_threaded>();
}

void Test::test_slab_allocator_threads()
{
    test_first_slab_sizes<single_threaded>(std::make_integer_sequence<u32, 7>{});
    test_first_slab_sizes<multi_threaded>(std::make_integer_sequence<u32, 7>{});
    test_32_bit_arena_capacity();
    test_repeated_deallocation();
    test_batches_after_deallocation<single_threaded>();
    test_batches_after_deallocation<multi_threaded>();
    test_merge_over_summary_words();
    test_merge_over_shared_words();
    test_lock_free_poisoning();
    test_live_bytes_with_deallocating_threads();
    test_one_allocating_thread();
    test_multi_threaded<slab::memory_resource<tag_multi_threaded, without_guard_pages(multi_threaded)>>();
    test_multi_threaded<
        slab::memory_resource<tag_multi_threaded, with_thread_cache(without_guard_pages(multi_threaded))>>();
    test_thread_cache_buffers_freed_at_thread_exit();
    test_thread_cache_buffers_freed_at_resource_destruction();
    test_threads_creating_and_reclaiming_slabs();
    test_concurrent_reclamation();
    test_concurrent_maintenance<multi_threaded, 16, false>();
    test_concurrent_maintenance<multi_threaded, 16, true>();
    test_concurrent_maintenance<multi_threaded, 1024, false>();
    test_concurrent_maintenance<multi_threaded, 1024, true>();
    test_threads_creating_slabs_past_bytes_until_superpages();
    test_operator_new_large_buffers<single_threaded, 1>();
    test_operator_new_large_buffers<single_threaded, 8192>();
    test_operator_new_large_buffers<multi_threaded, 1>();
    test_operator_new_large_buffers<multi_threaded, 8192>();
    test_deallocating_while_allocating<multi_threaded, true>();
    test_deallocating_while_allocating<multi_threaded, false>();
    test_guard_pages_with_deallocating_threads();
    test_slab_given_back_in_merge<multi_threaded>();
    test_slabs_emptied_while_pool_locked();
    test_kept_slab_and_other_slab_emptied_at_once();
    test_kept_slab_emptied_again_given_back();
    test_kept_slab_emptied_after_empty_slab_check();
    test_emptied_slab_bytes_with_deallocating_threads<false>();
    test_emptied_slab_bytes_with_deallocating_threads<true>();
    test_array_extent_sizes<single_threaded, 16>();
    test_array_extent_sizes<multi_threaded, 16>();
    test_array_extent_sizes<single_threaded, 8192>();
    test_array_extent_sizes<multi_threaded, 8192>();
    test_fitting_free_extents_at_capacity<single_threaded, 16>();
    test_fitting_free_extents_at_capacity<multi_threaded, 16>();
    test_fitting_free_extents_at_capacity<single_threaded, 8192>();
    test_fitting_free_extents_at_capacity<multi_threaded, 8192>();
    test_fitting_free_extents_at_capacity<single_threaded, 16, true>();
    test_fitting_free_extents_at_capacity<multi_threaded, 16, true>();
    test_fitting_free_extents_at_capacity<single_threaded, 8192, true>();
    test_fitting_free_extents_at_capacity<multi_threaded, 8192, true>();
    test_array_extents_freed_by_other_thread<multi_threaded>();
    test_array_freed_during_give_back<multi_threaded>();
#ifndef FM_NO_DEBUG3
    test_arrays_freed_and_allocated_during_decommit();
    test_adjacent_extents_decommitted_concurrently();
    test_unused_memory_released_during_automatic_decommitting();
    test_slabs_given_back_decommitted_with_pool_unlocked();
#endif
    test_slab_emptied_after_give_back<multi_threaded>();
    test_unused_new_slab_reclaimed<multi_threaded, false, 1024>();
    test_unused_new_slab_reclaimed<multi_threaded, true, 1024>();
    test_unused_new_slab_reclaimed<multi_threaded, false, 16>();
    test_unused_new_slab_reclaimed<multi_threaded, true, 16>();
    test_committed_slab_count_during_creation();
    test_full_reservation_reclaiming_slab_of_locked_pool();
    test_full_reservation_taking_extent_freed_while_arena_locked();
    test_decommit_pass_started_by_extents_freed_while_recommitting();
    test_free_into_slab_with_unfinished_free();
    test_free_into_slab_with_unfinished_push();
    test_full_reservation_reclaiming_slab_with_unfinished_push();
    test_slab_emptied_with_unfinished_push();
    test_slab_emptied_while_locked_with_unfinished_push();
    test_pools_per_type_created_by_threads(std::make_integer_sequence<u32, 8>{});
    test_large_array_deallocated_during_first_slab_creation<multi_threaded>();
    [[maybe_unused]] static const bool is_pool_index_assignment_tested = [] {
        test_pool_per_type_indexes_assigned_by_racing_threads();
        return true;
    }();
    test_sparse_pool_pointers<single_threaded, slab::buffer_source::slabs>(std::make_integer_sequence<u32, 6>{});
    test_sparse_pool_pointers<multi_threaded, slab::buffer_source::slabs>(std::make_integer_sequence<u32, 6>{});
    test_sparse_pool_pointers<single_threaded, slab::buffer_source::operator_new>(std::make_integer_sequence<u32, 6>{});
    test_sparse_pool_pointers<multi_threaded, slab::buffer_source::operator_new>(std::make_integer_sequence<u32, 6>{});
}

} // namespace floormat
