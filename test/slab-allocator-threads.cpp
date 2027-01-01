#include "app.hpp"
#include "slab-allocator-common.hpp"
#include "thread-cpu-time.hpp"
#include "compat/slab-allocator.inl"
#include "compat/slab-allocator-std.hpp"
#include "compat/chase-lev-deque.inl"
#include "random/random.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <mutex>
#include <random>
#include <tuple>
#include <utility>
#include <cr/Array.h>

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

template<u32 I> struct distinct_16_byte_object { u64 words[2]; };
template<u32 I> struct sparse_pool_object { u64 words[2]; };

template<slab::thread_model Model, u32 Size, u32 Align = 1, bool IsEmptySlabGivenBack = true, bool IsArray = false>
[[fm_noinline]] void test_first_slab()
{
    struct alignas(Align) T { char bytes[Size]; };
    constexpr slab::tunables settings{.max_first_slab_bytes = 8 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<void, settings>;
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
[[fm_noinline]] void test_first_slab_sizes(std::integer_sequence<u32, I...>)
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

[[fm_noinline]] void test_32_bit_arena_capacity()
{
    if constexpr (sizeof(void*) == 4)
    {
        constexpr slab::tunables settings{.bytes_until_superpages = slab::tunables::no_superpages,
                                          .buffer_source = slab::buffer_source::slabs};
        using R = slab::memory_resource<void, settings>;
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

[[fm_noinline]] void test_repeated_deallocation()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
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
[[fm_noinline]] void test_batches_after_deallocation()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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

[[fm_noinline]] void test_shuffled_frees_in_4096_buffer_slabs()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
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

bool is_buffer_freed_and_reused(u32 i, u32 num_buffers_per_slab)
{
    const u32 slab = i / num_buffers_per_slab;
    if (slab == 3 || slab == 7 || slab == 8 || slab == 12)
        return i % num_buffers_per_slab != 0;
    else
        return (slab == 0 || slab == 5 || slab == 10 || slab == 16) && i % num_buffers_per_slab == 4;
}

[[fm_noinline]] void test_only_freed_buffers_poisoned_and_reused()
{
    using T = u32_array<1793>;
    constexpr slab::tunables tunables = [] {
        slab::tunables t = without_guard_pages(multi_threaded);
        t.max_slab_bytes = 64 << 10;
        return t;
    }();
    using R = slab::memory_resource<void, tunables>;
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
        if (is_buffer_freed_and_reused(i, num_buffers_per_slab))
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
            fm_assert(is_poisoned(p[i] + 16) == is_buffer_freed_and_reused(i, num_buffers_per_slab));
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
        fm_assert(has_pattern(p[i], sizeof(T), is_buffer_freed_and_reused(i, num_buffers_per_slab) ? n + i : i));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_lock_free_poisoning()
{
#if fm_ASAN
    using R = slab::memory_resource<void, Tunables>;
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

template<slab::tunables Tunables>
[[fm_noinline]] void test_live_bytes_with_deallocating_threads()
{
    using R = slab::memory_resource<void, Tunables>;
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

template<slab::tunables Tunables, u32 NumDeallocatingThreads = 3, u32 MaxBuffersOut = 256>
[[fm_noinline]] void test_one_allocating_thread()
{
    using R = slab::memory_resource<void, Tunables>;
    R r;
    const slab::allocator<stamped_buffer, R> a{&r};
    constexpr u32 num_buffers = 40000, num_deallocating_threads = NumDeallocatingThreads;
    constexpr u32 max_buffers_out = MaxBuffersOut;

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
[[fm_noinline]] void test_multi_threaded()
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

template<slab::tunables Tunables>
[[fm_noinline]] void test_thread_cache_buffers_freed_at_thread_exit()
{
    using R = slab::memory_resource<void, Tunables>;
    R r;
    run_threads<2>([&](u32 i) {
        // volatile keeps the size from constant folding, so allocate_array() goes through allocate_array_buffer.
        volatile usize array_bytes = 48 + i;
        void* buffers[100];
        void* arrays[100];
        for (void*& p : buffers)
            p = r.template allocate<64, 8>();
        for (void*& p : arrays)
            p = r.template allocate_array<8>(array_bytes);
        for (void* p : buffers)
            r.template deallocate<64, 8>(p);
        for (void* p : arrays)
            r.template deallocate_array<8>(p, array_bytes);
        const auto& s = *r.template pool_state<64, 8>();
        fm_assert(slab::detail::current_thread_cache.bins[s.thread_cache_key]->num_buffers > 0);
    });
    fm_assert(r.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_thread_cache_buffers_freed_at_resource_destruction()
{
    using R = slab::memory_resource<void, Tunables>;
    auto* const r = new R;
    Latch is_buffer_cached{1}, is_resource_destroyed{1};
    std::thread t{[&] {
        r->template deallocate<64, 8>(r->template allocate<64, 8>());
        is_buffer_cached.count_down();
        is_resource_destroyed.wait();
        // r2's pool may get the destroyed pool's key.
        R r2;
        r2.template deallocate<64, 8>(r2.template allocate<64, 8>());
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

template<slab::tunables Tunables>
[[fm_noinline]] void test_deallocating_while_allocating()
{
    using R = slab::memory_resource<void, Tunables>;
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

// Replaces random buffers of a pool whose ownership records take over 512 KiB.
template<u32 BufferBytes>
[[fm_noinline]] void test_random_replacement_in_large_pool()
{
    using R = slab::memory_resource<void, with_8_kib_slabs(multi_threaded, true)>;
    constexpr auto P = R::template pool_constants<BufferBytes, 16>;
    using record = slab::detail::slab_ownership_record<P.num_bitmap_words_per_slab>;
    constexpr u32 num_slabs = (600 << 10) / sizeof(record), n = num_slabs * P.num_buffers_per_slab;
    constexpr u32 num_threads = 2, num_rounds = 200, num_buffers_per_round = 256;
    R r;
    auto allocate_stamped = [&](u32 i) {
        auto* const b = static_cast<stamped_buffer*>(r.template allocate<BufferBytes, 16>());
        write_stamp(*b, i);
        return b;
    };
    Array<void*> buffers{NoInit, n};
    for (u32 i = 0; i < n; i++)
        buffers[i] = allocate_stamped(i);
    run_threads<num_threads>([&](u32 t) {
        std::mt19937_64 rng{t + 1};
        std::uniform_int_distribution<u32> index{0, n - 1};
        for (u32 round = 0; round < num_rounds; round++)
        {
            u32 freed[num_buffers_per_round], num_freed = 0;
            for (u32 j = 0; j < num_buffers_per_round; j++)
            {
                const u32 i = index(rng);
                if (auto* const b = static_cast<stamped_buffer*>(atomic_exchange(&buffers[i], nullptr)))
                {
                    fm_assert(read_stamp(*b) == i);
                    r.template deallocate<BufferBytes, 16>(b);
                    freed[num_freed++] = i;
                }
            }
            for (u32 j = 0; j < num_freed; j++)
                atomic_store(&buffers[freed[j]], allocate_stamped(freed[j]));
        }
    });
    fm_assert((r.template num_allocated_buffers<BufferBytes, 16>() == n));
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(read_stamp(*static_cast<stamped_buffer*>(buffers[i])) == i);
        r.template deallocate<BufferBytes, 16>(buffers[i]);
    }
    fm_assert((r.template num_allocated_buffers<BufferBytes, 16>() == 0));
}

using thread_owned_slab_resource =
    slab::memory_resource<void, without_guard_pages(multi_threaded)>;

template<usize Size = 64, usize Align = 8, typename R>
u32 load_slab_owner(const R& r, u32 slab)
{
    constexpr u32 num_words = R::template pool_constants<Size, Align>.num_bitmap_words_per_slab;
    using record = slab::detail::slab_ownership_record<num_words>;
    const void* const records_memory = r.template pool_state<Size, Align>()->ownership_records;
    const auto* const records = static_cast<const record*>(records_memory);
    return atomic_load(&records[slab].owner, memory_order::relaxed);
}

u32 load_calling_thread_owner_id()
{
    return slab::detail::current_thread_cache.slab_owner_id;
}

constexpr u32 has_remote_deallocations_bit = slab::detail::has_remote_deallocations_bit;

[[fm_noinline]] void test_remote_deallocation_collected_when_slab_runs_out()
{
    using R = thread_owned_slab_resource;
    constexpr u32 n = R::pool_constants<64, 8>.num_buffers_in_first_slab;
    R r;
    Array<char*> buffers{NoInit, n};
    buffers[0] = static_cast<char*>(r.allocate<64, 8>());
    std::thread{[&] { r.deallocate<64, 8>(buffers[0]); }}.join();
    fm_assert(load_slab_owner(r, 0) == (load_calling_thread_owner_id() | has_remote_deallocations_bit));
    for (u32 i = 1; i < n; i++)
        buffers[i] = static_cast<char*>(r.allocate<64, 8>());
    for (u32 i = 1; i < n; i++)
        fm_assert(buffers[i] == buffers[0] + i * 64);
    char* const p = static_cast<char*>(r.allocate<64, 8>());
    fm_assert(p == buffers[0]);
    fm_assert(load_slab_owner(r, 0) == slab::detail::no_owner);
    for (char* q : buffers)
        r.deallocate<64, 8>(q);
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

[[fm_noinline]] void test_full_slab_claimed_by_deallocating_thread()
{
    using R = thread_owned_slab_resource;
    constexpr u32 n = R::pool_constants<64, 8>.num_buffers_in_first_slab;
    constexpr u32 freed_index = n / 3;
    R r;
    Array<char*> buffers{NoInit, n};
    for (char*& p : buffers)
        p = static_cast<char*>(r.allocate<64, 8>());
    fm_assert(load_slab_owner(r, 0) == slab::detail::no_owner);
    std::thread{[&] {
        r.deallocate<64, 8>(buffers[freed_index]);
        free_cached_buffers(r);
        fm_assert(load_slab_owner(r, 0) == load_calling_thread_owner_id());
    }}.join();
    fm_assert(load_slab_owner(r, 0) == slab::detail::owned_by_pool);
    fm_assert(r.allocate<64, 8>() == buffers[freed_index]);
    for (char* p : buffers)
        r.deallocate<64, 8>(p);
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

// One flush of the other thread's cache frees buffers of three slabs that this thread owns.
[[fm_noinline]] void test_buffers_of_several_slabs_freed_by_other_thread(bool is_shuffled)
{
    using R = thread_owned_slab_resource;
    constexpr auto P = R::pool_constants<64, 8>;
    constexpr u32 num_slabs = 3, num_freed_remotely_per_slab = 16, index_step = 5;
    static_assert(P.num_buffers_in_first_slab > num_freed_remotely_per_slab * index_step);
    static_assert(num_freed_remotely_per_slab * index_step > 64);
    const auto buffer_index = [](u32 slab, u32 i) {
        return slab ? P.num_buffers_in_first_slab + (slab - 1) * P.num_buffers_per_slab + i : i;
    };
    R r;
    Array<char*> buffers{NoInit, buffer_index(num_slabs, 0)};
    for (char*& p : buffers)
        p = static_cast<char*>(r.allocate<64, 8>());
    Array<char*> freed{NoInit, num_slabs * (1 + num_freed_remotely_per_slab)};
    for (u32 k = 0; k < num_slabs; k++)
    {
        freed[k] = buffers[buffer_index(k, 0)];
        r.deallocate<64, 8>(freed[k]);
        for (u32 i = 0; i < num_freed_remotely_per_slab; i++)
            freed[num_slabs + k * num_freed_remotely_per_slab + i] = buffers[buffer_index(k, (i + 1) * index_step)];
    }
    free_cached_buffers(r);
    const ArrayView<char*> freed_remotely = freed.exceptPrefix(num_slabs);
    if (is_shuffled)
        std::shuffle(freed_remotely.begin(), freed_remotely.end(), std::minstd_rand{1});
    std::thread{[&] {
        for (char* p : freed_remotely)
            r.deallocate<64, 8>(p);
        free_cached_buffers(r);
    }}.join();
    for (u32 k = 0; k < num_slabs; k++)
        fm_assert(load_slab_owner(r, k) == (load_calling_thread_owner_id() | has_remote_deallocations_bit));
    fm_assert((r.num_allocated_buffers<64, 8>() == buffers.size() - freed.size()));

    Array<char*> allocated{NoInit, freed.size()};
    for (char*& p : allocated)
        p = static_cast<char*>(r.allocate<64, 8>());
    std::sort(allocated.begin(), allocated.end());
    std::sort(freed.begin(), freed.end());
    fm_assert(std::equal(allocated.begin(), allocated.end(), freed.begin()));
    for (u32 k = 0; k < num_slabs; k++)
        fm_assert(load_slab_owner(r, k) == slab::detail::no_owner);
    for (char* p : buffers)
        r.deallocate<64, 8>(p);
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

[[fm_noinline]] void test_slab_claimed_during_remote_deallocation()
{
    using R = thread_owned_slab_resource;
    constexpr auto P = R::pool_constants<64, 8>;
    constexpr u32 n = P.num_buffers_in_first_slab, freed_index = n / 3, remotely_freed_index = n / 2;
    using record = slab::detail::slab_ownership_record<P.num_bitmap_words_per_slab>;
    R r;
    Array<char*> buffers{NoInit, n};
    for (char*& p : buffers)
        p = static_cast<char*>(r.allocate<64, 8>());
    fm_assert(load_slab_owner(r, 0) == slab::detail::no_owner);
    // Does what another thread's deallocate() does before it loads the owner word.
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.pool_state<64, 8>());
    record& slab0 = static_cast<record*>(s.ownership_records)[0];
    constexpr u32 w = remotely_freed_index / 64;
    atomic_fetch_or(&slab0.remote_deallocations.words[w], u64{1} << (remotely_freed_index % 64));
    atomic_fetch_or(&slab0.remote_deallocations.summary, u64{1} << w);
    s.num_allocated_buffers--;
#ifndef FM_NO_DEBUG3
    auto* const pool = slab::detail::current_thread_cache.bins[s.thread_cache_key]->pool;
    slab::detail::remove_allocation_record(buffers[remotely_freed_index],
                                           {.owner = pool, .bytes = 0, .alignment_shift = 0});
#endif

    r.deallocate<64, 8>(buffers[freed_index]);
    fm_assert((r.num_allocated_buffers<64, 8>() == n - 2));
    const u32 id = load_calling_thread_owner_id();
    fm_assert(load_slab_owner(r, 0) == id);
    u32 owner = id;
    fm_assert(atomic_compare_exchange(&slab0.owner, owner, id | has_remote_deallocations_bit));
    fm_assert(r.allocate<64, 8>() == buffers[freed_index]);
    fm_assert(r.allocate<64, 8>() == buffers[remotely_freed_index]);
    fm_assert(load_slab_owner(r, 0) == slab::detail::no_owner);
    for (char* p : buffers)
        r.deallocate<64, 8>(p);
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

[[fm_noinline]] void test_remote_deallocations_delayed_until_cached_buffers_freed()
{
    using R = thread_owned_slab_resource;
    constexpr u32 num_buffers = 8;
    R r;
    char* buffers[num_buffers];
    for (char*& p : buffers)
        p = static_cast<char*>(r.allocate<64, 8>());
    const u32 owner_id = load_calling_thread_owner_id();
    std::thread{[&] {
        for (char* p : buffers)
            r.deallocate<64, 8>(p);
        fm_assert(load_slab_owner(r, 0) == owner_id);
        free_cached_buffers(r);
        fm_assert(load_slab_owner(r, 0) == (owner_id | has_remote_deallocations_bit));
    }}.join();
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
    fm_assert(load_slab_owner(r, 0) == slab::detail::owned_by_pool);
}

[[fm_noinline]] void test_owned_slabs_abandoned_at_thread_exit()
{
    using R = thread_owned_slab_resource;
    constexpr u32 num_buffers = 23, own_freed_index = 3, remotely_freed_index = 11;
    R r;
    char* buffers[num_buffers];
    std::thread{[&] {
        for (u32 i = 0; i < num_buffers; i++)
        {
            buffers[i] = static_cast<char*>(r.allocate<64, 8>());
            write_pattern(buffers[i], 64, 9001 + i);
        }
        r.deallocate<64, 8>(buffers[own_freed_index]);
        std::thread{[&] { r.deallocate<64, 8>(buffers[remotely_freed_index]); }}.join();
    }}.join();
    fm_assert(load_slab_owner(r, 0) == slab::detail::owned_by_pool);
    fm_assert(r.allocate<64, 8>() == buffers[own_freed_index]);
    fm_assert(load_slab_owner(r, 0) == load_calling_thread_owner_id());
    fm_assert(r.allocate<64, 8>() == buffers[remotely_freed_index]);
    for (u32 i = 0; i < num_buffers; i++)
    {
        fm_assert(i == own_freed_index || i == remotely_freed_index || has_pattern(buffers[i], 64, 9001 + i));
        r.deallocate<64, 8>(buffers[i]);
    }
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

[[fm_noinline]] void test_slab_emptied_by_remote_deallocations_given_back()
{
    using R = thread_owned_slab_resource;
    constexpr u32 num_buffers = 29;
    R r;
    char* buffers[num_buffers];
    for (char*& p : buffers)
        p = static_cast<char*>(r.allocate<64, 8>());
    std::thread{[&] {
        for (char* p : buffers)
            r.deallocate<64, 8>(p);
    }}.join();
    fm_assert(load_slab_owner(r, 0) == (load_calling_thread_owner_id() | has_remote_deallocations_bit));
    r.release_unused_memory();
    fm_assert((r.num_committed_slabs<64, 8>() == 0));
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

// A thread calls release_unused_memory(), then waits while another thread empties the slab it allocated from.
[[fm_noinline]] void test_slab_emptied_after_allocating_thread_released_memory()
{
    using R = thread_owned_slab_resource;
    R r;
    void* p = nullptr;
    Latch is_memory_released{1}, is_slab_count_read{1};
    std::thread t{[&] {
        p = r.allocate<64, 8>();
        r.release_unused_memory();
        is_memory_released.count_down();
        is_slab_count_read.wait();
    }};
    is_memory_released.wait();
    fm_assert((r.num_allocated_buffers<64, 8>() == 1));
    r.deallocate<64, 8>(p);
    r.release_unused_memory();
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
    fm_assert((r.num_committed_slabs<64, 8>() == 0));
    is_slab_count_read.count_down();
    t.join();
}

// One thread allocates and the others only free, keeping a few buffers of each batch.
template<u32 NumDeallocatingThreads>
[[fm_noinline]] void test_slabs_of_deallocating_threads_reused_by_allocating_thread()
{
    using R = thread_owned_slab_resource;
    constexpr auto P = R::pool_constants<1024, 16>;
    constexpr u32 num_rounds = 400, batch = 509, kept_interval = 251;
    constexpr u32 num_kept_per_round = (batch + kept_interval - 1) / kept_interval;
    R r;
    std::array<void*, batch> buffers;
    Array<void*> kept{NoInit, num_rounds * num_kept_per_round};
    u32 num_kept = 0;
    // The threads run one after another. The allocating thread is the first in each round.
    volatile u32 turn = 0;
    const auto wait_for_turn = [&](u32 t) {
        for (u32 x; (x = atomic_load(&turn, memory_order::acquire)) != t; )
            atomic_wait(&turn, x, memory_order::acquire);
    };
    const auto end_turn = [&](u32 t) {
        atomic_store(&turn, t + 1, memory_order::release);
        atomic_notify_all(&turn);
    };
    constexpr u32 num_turns_per_round = NumDeallocatingThreads + 1;
    std::array<std::thread, NumDeallocatingThreads> threads;
    for (u32 n = 0; n < NumDeallocatingThreads; n++)
        threads[n] = std::thread{[&, n] {
            for (u32 round = 0; round < num_rounds; round++)
            {
                const u32 t = round * num_turns_per_round + n + 1;
                wait_for_turn(t);
                for (u32 i = n; i < batch; i += NumDeallocatingThreads)
                    if (i % kept_interval)
                        r.deallocate<1024, 16>(buffers[i]);
                    else
                        kept[num_kept++] = buffers[i];
                end_turn(t);
            }
        }};
    for (u32 round = 0; round < num_rounds; round++)
    {
        const u32 t = round * num_turns_per_round;
        wait_for_turn(t);
        for (void*& p : buffers)
            p = r.allocate<1024, 16>();
        end_turn(t);
    }
    wait_for_turn(num_rounds * num_turns_per_round);
    fm_assert(num_kept == kept.size());
    // Twice the slabs that the kept buffers and one batch fill, and 8 more.
    const u32 max_slabs = 2 * (num_kept + batch) / P.num_buffers_per_slab + 8;
    const u32 num_slabs = r.num_committed_slabs<1024, 16>();
    if (num_slabs > max_slabs)
        fm_abort("%u buffers hold %u slabs, more than %u", num_kept, num_slabs, max_slabs);
    for (std::thread& t : threads)
        t.join();
    for (void* p : kept)
        r.deallocate<1024, 16>(p);
    fm_assert((r.num_allocated_buffers<1024, 16>() == 0));
}

// A long-lived thread and the calling one use many resources, each destroyed before the next is created.
[[fm_noinline]] void test_thread_cache_bins_deleted_at_resource_destruction()
{
    using R = thread_owned_slab_resource;
    constexpr u32 num_resources = 300;
    auto count_bins = [] {
        const auto& cache = slab::detail::current_thread_cache;
        u32 ret = 0;
        for (u32 i = 0; i < cache.num_bins; i++)
            ret += cache.bins[i] != nullptr;
        return ret;
    };
    auto use_two_pools = [](R& r) {
        r.deallocate<64, 8>(r.allocate<64, 8>());
        r.deallocate<1024, 16>(r.allocate<1024, 16>());
    };
    R* r = nullptr;
    volatile u32 turn = 0;
    const u32 num_bins_before = count_bins();
    u32 num_bins_of_thread = (u32)-1, bin_array_size_of_thread = (u32)-1;
    std::thread t{[&] {
        for (u32 i = 0; i < num_resources; i++)
        {
            atomic_wait(&turn, 2 * i, memory_order::acquire);
            use_two_pools(*r);
            atomic_store(&turn, 2 * i + 2, memory_order::release);
            atomic_notify_one(&turn);
        }
        atomic_wait(&turn, 2 * num_resources, memory_order::acquire);
        num_bins_of_thread = count_bins();
        bin_array_size_of_thread = slab::detail::current_thread_cache.num_bins;
    }};
    for (u32 i = 0; i < num_resources; i++)
    {
        r = new R;
        use_two_pools(*r);
        atomic_store(&turn, 2 * i + 1, memory_order::release);
        atomic_notify_one(&turn);
        atomic_wait(&turn, 2 * i + 1, memory_order::acquire);
        delete r;
    }
    atomic_store(&turn, 2 * num_resources + 1, memory_order::release);
    atomic_notify_one(&turn);
    t.join();
    fm_assert(count_bins() == num_bins_before);
    fm_assert(num_bins_of_thread == 0);
    // Without key reuse, the array needs an entry for each pool ever created.
    fm_assert(bin_array_size_of_thread < num_resources);
}

// A thread exits while another one holds the lock of a pool whose buffers it cached.
[[fm_noinline]] void test_bin_created_while_exiting_thread_waits_for_pool()
{
    using R = thread_owned_slab_resource;
    using std::chrono::steady_clock;
    R r;
    Latch is_buffer_cached{1}, is_pool_locked{1}, is_thread_exiting{1};
    volatile u32 is_bin_created = 0;
    void* const p = r.allocate<64, 8>();
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.pool_state<64, 8>());
    std::thread exiting_thread{[&] {
        r.deallocate<64, 8>(r.allocate<64, 8>());
        is_buffer_cached.count_down();
        is_pool_locked.wait();
    }};
    // Started first, because Windows starts no thread while another one runs its thread_local destructors.
    std::thread creating_thread{[&] {
        is_thread_exiting.wait();
        R r2;
        r2.deallocate<64, 8>(r2.allocate<64, 8>());
        atomic_store(&is_bin_created, 1u, memory_order::release);
    }};
    is_buffer_cached.wait();
    slab::detail::lock_pool(s);
    is_pool_locked.count_down();
    // Long enough for the thread to exit up to where it waits for the pool.
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    is_thread_exiting.count_down();
    const auto deadline = steady_clock::now() + std::chrono::seconds{10};
    while (!atomic_load(&is_bin_created, memory_order::acquire) && steady_clock::now() < deadline)
        std::this_thread::yield();
    const bool is_bin_created_while_pool_locked = atomic_load(&is_bin_created, memory_order::acquire);
    slab::detail::unlock_pool(s);
    creating_thread.join();
    exiting_thread.join();
    fm_assert(is_bin_created_while_pool_locked);
    r.deallocate<64, 8>(p);
    fm_assert((r.num_allocated_buffers<64, 8>() == 0));
}

[[fm_noinline]] void test_owned_slabs_abandoned_at_resource_destruction()
{
    using R = thread_owned_slab_resource;
    auto* const r = new R;
    Latch is_slab_owned{1}, is_resource_destroyed{1};
    std::thread t{[&] {
        void* const p = r->allocate<64, 8>();
        r->deallocate<64, 8>(r->allocate<64, 8>());
        std::thread{[&] { r->deallocate<64, 8>(p); }}.join();
        is_slab_owned.count_down();
        is_resource_destroyed.wait();
        R r2;
        r2.deallocate<64, 8>(r2.allocate<64, 8>());
    }};
    is_slab_owned.wait();
    // Fails in destroy_pool() unless destruction takes over the thread's count of allocated buffers.
    delete r;
    is_resource_destroyed.count_down();
    t.join();
}

constexpr slab::tunables with_max_kept_empty_owned_slab_bytes(slab::tunables tunables, u32 bytes)
{
    tunables.max_kept_empty_owned_slab_bytes = bytes;
    return tunables;
}

[[fm_noinline]] void test_empty_owned_slabs_kept_up_to_limit()
{
    constexpr auto tunables = without_guard_pages(multi_threaded);
    constexpr u32 slab_bytes = slab::detail::pool_constants{16384, 16, tunables}.slab_bytes;
    using R = slab::memory_resource<void, with_max_kept_empty_owned_slab_bytes(tunables, slab_bytes)>;
    constexpr auto P = R::pool_constants<16384, 16>;
    static_assert(P.max_kept_empty_owned_slabs == 1);
    constexpr u32 n0 = P.num_buffers_in_first_slab, n = P.num_buffers_per_slab;
    R r;
    Array<void*> buffers{NoInit, n0 + 2*n + 1};
    for (void*& p : buffers)
        p = r.allocate<16384, 16>();
    const u32 id = load_calling_thread_owner_id();
    for (u32 k = 0; k < 3; k++)
        fm_assert(load_slab_owner<16384, 16>(r, k) == slab::detail::no_owner);
    fm_assert(load_slab_owner<16384, 16>(r, 3) == id);
    for (u32 i = n0; i < n0 + n; i++)
        r.deallocate<16384, 16>(buffers[i]);
    fm_assert(load_slab_owner<16384, 16>(r, 1) == id);
    for (u32 i = n0 + n; i < n0 + 2*n; i++)
        r.deallocate<16384, 16>(buffers[i]);
    fm_assert(load_slab_owner<16384, 16>(r, 2) == slab::detail::owned_by_pool);
    fm_assert(load_slab_owner<16384, 16>(r, 1) == id);
    Array<void*> more{NoInit, n};
    for (void*& p : more)
        p = r.allocate<16384, 16>();
    fm_assert(load_slab_owner<16384, 16>(r, 3) == slab::detail::no_owner);
    fm_assert(more[n - 1] == buffers[n0]);
    for (void* p : more)
        r.deallocate<16384, 16>(p);
    for (u32 i = 0; i < n0; i++)
        r.deallocate<16384, 16>(buffers[i]);
    r.deallocate<16384, 16>(buffers[n0 + 2*n]);
    fm_assert((r.num_allocated_buffers<16384, 16>() == 0));
}

template<u32 Size>
[[fm_noinline]] void test_slabs_emptied_in_address_order()
{
    constexpr auto tunables = without_guard_pages(multi_threaded);
    constexpr u32 slab_bytes = slab::detail::pool_constants{Size, 16, tunables}.slab_bytes;
    using R = slab::memory_resource<void, with_max_kept_empty_owned_slab_bytes(tunables, slab_bytes)>;
    constexpr auto P = R::template pool_constants<Size, 16>;
    static_assert(P.max_kept_empty_owned_slabs == 1);
    constexpr u32 bin_capacity = slab::detail::thread_cache_bin_capacity(P.buffer_bytes);
    constexpr u32 n0 = P.num_buffers_in_first_slab, n = P.num_buffers_per_slab, num_buffers = n0 + 2*n + 1;
    static_assert(bin_capacity > 1 && bin_capacity < n0);
    R r;
    Array<char*> buffers{NoInit, num_buffers};
    for (char*& p : buffers)
        p = static_cast<char*>(r.template allocate<Size, 16>());
    check_buffers(buffers, Size);
    for (u32 i = n0; i < n0 + 2*n; i++)
        r.template deallocate<Size, 16>(buffers[i]);
    // Push the last buffers of slab 2 out of the bin. num_allocated_buffers() would also give back slab 1.
    for (u32 i = 0; i < bin_capacity; i++)
        r.template deallocate<Size, 16>(buffers[i]);
    fm_assert((load_slab_owner<Size, 16>(r, 1) == load_calling_thread_owner_id()));
    fm_assert((load_slab_owner<Size, 16>(r, 2) == slab::detail::owned_by_pool));
    fm_assert((r.template num_allocated_buffers<Size, 16>() == n0 + 1 - bin_capacity));
    for (u32 i = 0; i < num_buffers - 1; i++)
        if (i < bin_capacity || i >= n0)
            buffers[i] = static_cast<char*>(r.template allocate<Size, 16>());
    check_buffers(buffers, Size);
    // Leaves single free buffers between allocated ones, then takes them back.
    for (u32 i = 0; i < num_buffers; i += 3)
        r.template deallocate<Size, 16>(buffers[i]);
    fm_assert((r.template num_allocated_buffers<Size, 16>() == num_buffers - (num_buffers + 2) / 3));
    for (u32 i = 0; i < num_buffers; i += 3)
        buffers[i] = static_cast<char*>(r.template allocate<Size, 16>());
    check_buffers(buffers, Size);
    for (char* p : buffers)
        r.template deallocate<Size, 16>(p);
    fm_assert((r.template num_allocated_buffers<Size, 16>() == 0));
}

// Checks the calling thread's slabs and bin of r's pool against each other, and returns how many of the pool's
// buffers the bin holds.
template<u32 Size, typename R>
u32 check_owned_slabs_of_calling_thread(const R& r)
{
    constexpr auto P = R::template pool_constants<Size, 16>;
    constexpr u32 num_words = P.num_bitmap_words_per_slab, no_slab = (u32)-1;
    using record = slab::detail::slab_ownership_record<num_words>;
    const auto& cache = slab::detail::current_thread_cache;
    const auto* const s = r.template pool_state<Size, 16>();
    const u32 key = s ? atomic_load(&s->thread_cache_key, memory_order::relaxed) : (u32)-1;
    if (key >= cache.num_bins || !cache.bins[key])
        return 0;
    const auto& bin = *cache.bins[key];
    const auto& o = bin.owned_slabs;
    const void* const records_memory = s->ownership_records;
    const auto* const records = static_cast<const record*>(records_memory);
    auto is_owned = [&](u32 k) {
        return (atomic_load(&records[k].owner, memory_order::relaxed) & ~has_remote_deallocations_bit) ==
               cache.slab_owner_id;
    };
    auto count_free_buffers = [&](u32 k) {
        const auto& f = records[k].free_bitmap;
        u32 ret = 0;
        for (u32 w = 0; w < num_words; w++)
        {
            ret += (u32)std::popcount(f.words[w]);
            if constexpr (num_words > 1)
                fm_assert(!f.words[w] == !(f.summary & u64{1} << w));
        }
        const u32 num_buffers = k ? P.num_buffers_per_slab : P.num_buffers_in_first_slab;
        fm_assert(ret > 0 && ret <= num_buffers);
        if constexpr (num_words > 1)
            fm_assert(f.num_allocated_buffers == num_buffers - ret);
        return ret;
    };
    u32 num_owned = 0, num_empty = 0;
    for (u32 k = o.first_owned_slab, prev = no_slab; k != no_slab; prev = k, k = records[k].next_owned_slab)
    {
        fm_assert(is_owned(k) && k != o.current_slab && records[k].prev_owned_slab == prev);
        num_empty += count_free_buffers(k) == (k ? P.num_buffers_per_slab : P.num_buffers_in_first_slab);
        num_owned++;
    }
    fm_assert(num_owned == o.num_listed_slabs);
    fm_assert(num_empty == o.num_kept_empty_slabs && num_empty <= P.max_kept_empty_owned_slabs);
    fm_assert((o.current_slab == no_slab) == !o.current_slab_record);
    if (o.current_slab != no_slab)
    {
        fm_assert(is_owned(o.current_slab) && o.current_slab_record == &records[o.current_slab]);
        (void)count_free_buffers(o.current_slab);
        num_owned++;
    }
    auto& locked_pool_state = const_cast<slab::detail::pool_state<multi_threaded>&>(*s);
    // Another thread may be constructing the newest slab's record.
    slab::detail::lock_pool(locked_pool_state);
    for (u32 k = 0; k < s->num_slabs_created; k++)
        num_owned -= is_owned(k);
    slab::detail::unlock_pool(locked_pool_state);
    fm_assert(num_owned == 0);
    if (o.slab_bytes_of_last_deallocation)
    {
        const u32 k = o.slab_of_last_deallocation;
        const auto& f = static_cast<const slab::detail::slab_free_bitmap<num_words>*>(s->free_bitmaps)[k];
        fm_assert(R::tunables.is_slab_of_last_deallocation_cached && is_owned(k));
        fm_assert(o.record_of_last_deallocation == &records[k]);
        fm_assert(o.slab_bytes_of_last_deallocation == (k ? P.slab_bytes : P.first_slab_bytes));
        fm_assert(o.first_buffer_address_of_last_deallocation ==
                  s->arena_base + (usize)f.first_buffer_offset * 16);
    }
    fm_assert(bin.num_buffers <= bin.capacity);
    return bin.num_buffers;
}

// Frees runs of buffers in and out of address order, some of them allocated by other threads.
template<u32 Size, slab::tunables Tunables, u32 NumThreads>
[[fm_noinline]] void test_random_runs_freed()
{
    using R = slab::memory_resource<void, Tunables>;
    constexpr auto P = R::template pool_constants<Size, 16>;
    constexpr u32 num_rounds = 120, max_run = P.num_buffers_per_slab * 3 / 2 + 200, max_live = 3 * max_run;
    struct live_buffer { char* p; u32 serial; };
    constexpr auto is_address_less = [](live_buffer a, live_buffer b) { return (uptr)a.p < (uptr)b.p; };
    R r;
    Array<live_buffer> shared{NoInit, 2 * max_live * NumThreads};
    u32 num_shared = 0;
    std::mutex shared_lock;
    auto free_buffer = [&](live_buffer b) {
        fm_assert(has_pattern(b.p, Size, b.serial));
        r.template deallocate<Size, 16>(b.p);
    };
    auto check = [&](u32 num_live) {
        const u32 num_cached = check_owned_slabs_of_calling_thread<Size>(r);
        if constexpr (NumThreads == 1)
        {
            const auto* const s = r.template pool_state<Size, 16>();
            const auto& cache = slab::detail::current_thread_cache;
            const u32 n = s ? cache.bins[s->thread_cache_key]->owned_slabs.net_allocated_buffers : 0;
            fm_assert(!s || s->num_allocated_buffers + n == num_live + num_shared + num_cached);
        }
        else
            (void)num_cached;
    };
    for (u32 pass = 0; pass < 2; pass++)
    {
        auto run = [&](u32 t) {
            std::mt19937 rng{Size * 1009 + pass * 31 + t};
            auto random = [&](u32 bound) { return (u32)(rng() % bound); };
            Array<live_buffer> live{NoInit, max_live};
            u32 n = 0, serial = ((pass * NumThreads + t) << 24) + 1;
            for (u32 round = 0; round < num_rounds; round++)
            {
                const u32 bound = random(2) ? max_run : 80;
                const u32 op = random(8), num = std::min(1 + random(bound), op < 3 ? max_live - n : n);
                if (op < 3)
                    for (u32 i = 0; i < num; i++)
                    {
                        live[n] = {static_cast<char*>(r.template allocate<Size, 16>()), serial++};
                        write_pattern(live[n].p, Size, live[n].serial);
                        n++;
                    }
                else if (op == 3)
                {
                    const std::lock_guard lock{shared_lock};
                    std::shuffle(live.begin(), live.begin() + n, rng);
                    const u32 num_given = std::min(num, (u32)shared.size() - num_shared);
                    for (u32 i = 0; i < num_given; i++)
                        shared[num_shared++] = live[--n];
                    std::sort(shared.begin(), shared.begin() + num_shared, is_address_less);
                    const u32 num_taken = std::min(random(max_run), std::min(num_shared, max_live - n));
                    for (u32 i = 0; i < num_taken; i++)
                        live[n++] = shared[--num_shared];
                }
                else if (op == 4)
                {
                    if (random(4) == 0)
                    {
                        r.release_unused_memory();
                        fm_assert(check_owned_slabs_of_calling_thread<Size>(r) == 0);
                    }
                }
                else
                {
                    // Frees a run that ends anywhere in a slab, now and then with some of its buffers swapped.
                    std::sort(live.begin(), live.begin() + n, is_address_less);
                    auto* const run_begin = live.begin() + random(n - num + 1);
                    std::rotate(run_begin, run_begin + num, live.begin() + n);
                    auto* const freed = live.begin() + (n - num);
                    if (op == 6)
                        std::reverse(freed, freed + num);
                    else if (op == 7)
                        for (u32 i = 0; i < num / 6; i++)
                            std::swap(freed[random(num)], freed[random(num)]);
                    for (u32 i = 0; i < num; i++)
                        free_buffer(freed[i]);
                    n -= num;
                }
                check(n);
            }
            const std::lock_guard lock{shared_lock};
            for (u32 i = 0; i < n; i++)
                if (num_shared < shared.size())
                    shared[num_shared++] = live[i];
                else
                    free_buffer(live[i]);
        };
        if constexpr (NumThreads == 1)
            run(0);
        else
            run_threads<NumThreads>(run);
    }
    std::sort(shared.begin(), shared.begin() + num_shared, is_address_less);
    while (num_shared)
    {
        free_buffer(shared[--num_shared]);
        if (num_shared % 64 == 0)
            check(0);
    }
    fm_assert((r.template num_allocated_buffers<Size, 16>() == 0));
    r.release_unused_memory();
    fm_assert((r.template num_committed_slabs<Size, 16>() == 0));
}

constexpr slab::tunables without_slab_of_last_deallocation(slab::tunables tunables)
{
    tunables.is_slab_of_last_deallocation_cached = false;
    return tunables;
}

constexpr slab::tunables with_small_first_slab(slab::tunables tunables)
{
    tunables.max_first_slab_bytes = 8 << 10;
    tunables.is_empty_slab_given_back = false;
    return tunables;
}

template<u32... Sizes>
[[fm_noinline]] void test_random_runs_freed_from_sizes(std::integer_sequence<u32, Sizes...>)
{
    constexpr auto tunables = without_guard_pages(multi_threaded);
    constexpr auto kept_2 = with_max_kept_empty_owned_slab_bytes(tunables, 128 << 10);
    (test_random_runs_freed<Sizes, tunables, 1>(), ...);
    (test_random_runs_freed<Sizes, kept_2, 1>(), ...);
    (test_random_runs_freed<Sizes, kept_2, 3>(), ...);
    (test_random_runs_freed<Sizes, with_small_first_slab(kept_2), 1>(), ...);
    (test_random_runs_freed<Sizes, with_small_first_slab(kept_2), 3>(), ...);
    (test_random_runs_freed<Sizes, with_max_kept_empty_owned_slab_bytes(tunables, 0), 3>(), ...);
    (test_random_runs_freed<Sizes, without_slab_of_last_deallocation(kept_2), 3>(), ...);
}

// Each pool fills most of the reservation, so allocating takes back what the thread's bins of other pools hold.
template<u32... Sizes>
[[fm_noinline]] void test_full_reservation_emptying_bins_of_other_pools(std::integer_sequence<u32, Sizes...>)
{
    // GCC 16.2 crashes on `constexpr slab::tunables x{...}` in a template unless the braces are value-dependent.
    // https://gcc.gnu.org/bugzilla/show_bug.cgi?id=126811
    constexpr auto settings = slab::tunables{.arena_reservation_bytes = 4 << 20,
                                             .max_array_extent_bytes = 1 << 20,
                                             .bytes_until_superpages = slab::tunables::no_superpages,
                                             .thread_model = multi_threaded, .max_slab_bytes = 64 << 10,
                                             .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
    constexpr u32 num_sizes = sizeof...(Sizes), num_rounds = 4;
    R r;
    u32 num_emptied_bins = 0;
    auto fill_and_free = [&]<u32 Size>(std::integral_constant<u32, Size>) {
        Array<char*> buffers{NoInit, (13 << 18) / Size};
        for (u32 i = 0; i < buffers.size(); i++)
        {
            buffers[i] = static_cast<char*>(r.template allocate<Size, 16>());
            write_pattern(buffers[i], Size, i);
        }
        (void)check_owned_slabs_of_calling_thread<Size>(r);
        ((num_emptied_bins += Sizes != Size && r.template pool_state<Sizes, 16>() &&
                              !check_owned_slabs_of_calling_thread<Sizes>(r)), ...);
        for (u32 i = 0; i < buffers.size(); i++)
        {
            fm_assert(has_pattern(buffers[i], Size, i));
            r.template deallocate<Size, 16>(buffers[i]);
        }
        fm_assert(check_owned_slabs_of_calling_thread<Size>(r) > 0);
    };
    for (u32 round = 0; round < num_rounds; round++)
        (fill_and_free(std::integral_constant<u32, Sizes>{}), ...);
    // In the first round, the pools of later sizes don't exist yet.
    fm_assert(num_emptied_bins == num_rounds * num_sizes * (num_sizes - 1) - num_sizes * (num_sizes - 1) / 2);
    fm_assert(r.num_allocated_buffers() == 0);
}

u32 num_give_back_calls = 0;
void (*give_back_empty_slabs_of_all_pools)(void* resource, bool should_wait_for_held_locks) noexcept = nullptr;

void give_back_empty_slabs_once_both_threads_call(void* resource, bool should_wait_for_held_locks) noexcept
{
    atomic_fetch_add(&num_give_back_calls, 1u, memory_order::acq_rel);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
    while (atomic_load(&num_give_back_calls, memory_order::acquire) < 2)
    {
        fm_assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
    give_back_empty_slabs_of_all_pools(resource, should_wait_for_held_locks);
}

// In a full reservation, two threads each create a slab in the pool whose emptied slabs the other one keeps.
[[fm_noinline]] void test_full_reservation_creating_slabs_in_each_others_pools()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 4 << 20, .max_first_slab_bytes = 256 << 10,
                                      .max_array_extent_bytes = 2 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
    constexpr u32 array_bytes = 256 << 10;
    R r;
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    Latch slabs_emptied{2}, reservation_filled{1}, slabs_created{2};
    auto run = [&]<u32 Size, u32 OtherSize>(std::integer_sequence<u32, Size, OtherSize>) {
        Array<void*> buffers{NoInit, (1 << 20) / Size};
        for (void*& p : buffers)
            p = r.allocate<Size, 16>();
        for (void* p : buffers)
            r.deallocate<Size, 16>(p);
        slabs_emptied.count_down();
        reservation_filled.wait();
        void* const p = r.allocate<OtherSize, 16>();
        slabs_created.arrive_and_wait();
        r.deallocate<OtherSize, 16>(p);
    };
    std::thread threads[]{std::thread{[&] { run(std::integer_sequence<u32, 1024, 2048>{}); }},
                          std::thread{[&] { run(std::integer_sequence<u32, 2048, 1024>{}); }}};
    slabs_emptied.wait();
    void* arrays[settings.arena_reservation_bytes / array_bytes];
    u32 num_arrays = 0;
    while ((usize)(arena.max_bump_offset - arena.bump_offset) * 16 >= array_bytes)
        arrays[num_arrays++] = r.allocate_array<16>(array_bytes);
    num_give_back_calls = 0;
    give_back_empty_slabs_of_all_pools = arena.give_back_empty_slabs_of_all_pools;
    arena.give_back_empty_slabs_of_all_pools = &give_back_empty_slabs_once_both_threads_call;
    reservation_filled.count_down();
    for (std::thread& t : threads)
        t.join();
    fm_assert(num_give_back_calls >= 2);
    for (u32 i = 0; i < num_arrays; i++)
        r.deallocate_array<16>(arrays[i], array_bytes);
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_arrays_freed_by_other_thread_with_thread_owned_slabs()
{
    using R = thread_owned_slab_resource;
    constexpr u32 num_arrays = 100;
    R r;
    char* arrays[2][num_arrays];
    Latch is_allocating_done{2};
    run_threads<2>([&](u32 t) {
        // volatile keeps the size from constant folding, so allocate_array() goes through allocate_array_buffer.
        volatile usize array_bytes = 48 + t;
        for (u32 i = 0; i < num_arrays; i++)
        {
            arrays[t][i] = static_cast<char*>(r.allocate_array<8>(array_bytes));
            write_pattern(arrays[t][i], 48 + t, t * num_arrays + i);
        }
        is_allocating_done.arrive_and_wait();
        const u32 other = 1 - t;
        for (u32 i = 0; i < num_arrays; i++)
        {
            fm_assert(has_pattern(arrays[other][i], 48 + other, other * num_arrays + i));
            r.deallocate_array<8>(arrays[other][i], 48 + other);
        }
    });
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_guard_pages_with_deallocating_threads()
{
    constexpr u32 num_threads = 4, num_buffers = 1024;
    constexpr slab::tunables tunables{.thread_model = multi_threaded,
                                     .buffer_source = slab::buffer_source::guard_pages};
    using R = slab::memory_resource<void, tunables>;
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
[[fm_noinline]] void test_slabs_emptied_by_another_thread_given_back()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<48>, R> b{&r};
    constexpr auto P = R::template pool_constants<1024, 1>;
    constexpr u32 n = num_buffers_in_slabs(P, 3);
    char* p[n];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    const u32 bump_offset = r.arena().bump_offset;
    run_threads<1>([&](u32) {
        for (u32 i = P.num_buffers_in_first_slab; i < n; i++)
            a.deallocate(p[i]);
    });
    fm_assert(a.num_committed_slabs() == 2);
    char* const q = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);
    write_pattern(q, 48, 193);
    fm_assert(has_pattern(q, 48, 193));
    b.deallocate(q);
    for (u32 i = 0; i < P.num_buffers_in_first_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<bool IsEmptySlabGivenBack>
[[fm_noinline]] void test_emptied_slab_bytes_with_deallocating_threads()
{
    constexpr slab::tunables settings{.max_first_slab_bytes = 64 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .max_slab_bytes = 64 << 10,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<void, settings>;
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
[[fm_noinline]] void test_array_extent_sizes()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = usize{128} << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .max_slab_bytes = 8192,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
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
[[fm_noinline]] void test_array_extents_freed_by_other_thread()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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
    // Each deallocate() freed its extent before returning, since no other thread held the lock.
    fm_assert(r.arena().first_pending_extent == (u32)-1);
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

// Threads swap arrays through slots, so each frees arrays that others allocated while they allocate more.
[[fm_noinline]] void test_arrays_of_many_sizes_swapped_between_threads()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    constexpr u32 num_threads = 4, num_rounds = 4000, num_slots = 32, stamp_spacing = 256;
    R r;
    slab::std_allocator<u32, R> a{&r};
    void* volatile slots[num_slots] = {};
    // An array's first word holds its length. Its stamps start at the second word, stamp_spacing words apart.
    const auto check_stamps_and_deallocate = [&a](u32* p) {
        const u32 length = p[0];
        for (u32 i = 1; i < length; i += stamp_spacing)
            fm_assert(p[i] == p[1] + i - 1);
        a.deallocate(p, length);
    };
    run_threads<num_threads>([&](u32 t) {
        Random::splitmix64 state{t};
        for (u32 k = 0; k < num_rounds; k++)
        {
            const u64 random_bits = Random::next(state);
            // From 1 KiB to under 2 MiB, with every power of two equally likely.
            const u32 min_length = 256u << random_bits % 11;
            const u32 length = min_length + (u32)(random_bits >> 8) % min_length;
            u32* const p = a.allocate(length);
            p[0] = length;
            for (u32 i = 1; i < length; i += stamp_spacing)
                p[i] = (u32)(random_bits >> 32) + i;
            if (void* const q = atomic_exchange(&slots[(random_bits >> 40) % num_slots], p))
                check_stamps_and_deallocate(static_cast<u32*>(q));
            if (k % 256 == 255)
                r.release_unused_memory();
        }
    });
    for (void* const p : slots)
        if (p)
            check_stamps_and_deallocate(static_cast<u32*>(p));
    fm_assert(r.num_allocated_buffers() == 0);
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

[[fm_noinline]] void test_committed_slab_count_during_creation()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, settings>;
    R r;
    void* p = r.allocate<16, 16>();
    r.deallocate<16, 16>(p);
    r.release_unused_memory();
    fm_assert((r.num_committed_slabs<16, 16>() == 0));

    void* const other = r.allocate<64, 16>();
    void* const pending = r.allocate<128, 16>();
    r.deallocate<128, 16>(pending);
    free_cached_buffers(r);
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
    using R = slab::memory_resource<void, settings>;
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
        slab::detail::unlock_pool(s);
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
[[fm_noinline]] void test_full_reservation_reclaiming_slab_of_locked_pool()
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

// Another thread holds a pool's lock when release_unused_memory() is called.
[[fm_noinline]] void test_release_unused_memory_giving_back_slab_of_locked_pool()
{
    using R = thread_owned_slab_resource;
    R r;
    r.deallocate<64, 8>(r.allocate<64, 8>());
    fm_assert((r.num_committed_slabs<64, 8>() == 1));
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(*r.pool_state<64, 8>());
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs_of_all_pools = arena.give_back_empty_slabs_of_all_pools;
    arena.give_back_empty_slabs_of_all_pools = &count_then_give_back_empty_slabs_of_all_pools;
    num_calls_waiting_for_held_locks = 0;
    u8 is_memory_released = 0;
    Latch is_pool_locked{1};
    std::thread t{[&] {
        slab::detail::lock_pool(s);
        is_pool_locked.count_down();
        while (!atomic_load(&num_calls_waiting_for_held_locks, memory_order::acquire) &&
               !atomic_load(&is_memory_released, memory_order::acquire))
            std::this_thread::yield();
        slab::detail::unlock_pool(s);
    }};
    is_pool_locked.wait();
    r.release_unused_memory();
    atomic_store(&is_memory_released, u8{1}, memory_order::release);
    t.join();
    arena.give_back_empty_slabs_of_all_pools = original_give_back_empty_slabs_of_all_pools;
    fm_assert((r.num_committed_slabs<64, 8>() == 0));
}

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
        atomic_store(&arena.is_locked, 1u, memory_order::relaxed);
        r.template deallocate_array<16>(array_freed_while_arena_locked, array_freed_while_arena_locked_bytes);
        atomic_store(&arena.is_locked, 0u, memory_order::relaxed);
    }
}

[[fm_noinline]] void test_full_reservation_taking_extent_freed_while_arena_locked()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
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

void* buffer_freed_after_wait_for_held_locks = nullptr;

// Empties the pool's slab after the wait for held locks, then holds the pool's lock as another thread would.
template<typename R>
void give_back_empty_slabs_then_empty_slab_and_lock_pool(void* resource, bool should_wait_for_held_locks) noexcept
{
    original_give_back_empty_slabs_of_all_pools(resource, should_wait_for_held_locks);
    if (should_wait_for_held_locks && buffer_freed_after_wait_for_held_locks)
    {
        auto& r = *static_cast<R*>(resource);
        r.template deallocate<16, 16>(buffer_freed_after_wait_for_held_locks);
        buffer_freed_after_wait_for_held_locks = nullptr;
        free_cached_buffers(r);
        fm_assert(r.arena().first_pool_needing_empty_slab_check != (u32)-1);
        slab::detail::lock_pool(const_cast<slab::detail::pool_state<multi_threaded>&>(
            *r.template pool_state<16, 16>()));
    }
}

template<typename R>
void give_back_empty_slabs_then_unlock_pool(void* resource) noexcept
{
    original_give_back_empty_slabs(resource);
    auto& s = const_cast<slab::detail::pool_state<multi_threaded>&>(
        *static_cast<R*>(resource)->template pool_state<16, 16>());
    if (s.is_locked)
        slab::detail::unlock_pool(s);
}

// The last search before the abort skips a pool with an empty slab, since its lock is held.
[[fm_noinline]] void test_full_reservation_reclaiming_slab_emptied_after_wait_for_held_locks()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
    R r;
    buffer_freed_after_wait_for_held_locks = r.allocate<16, 16>();
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    original_give_back_empty_slabs = arena.give_back_empty_slabs;
    original_give_back_empty_slabs_of_all_pools = arena.give_back_empty_slabs_of_all_pools;
    arena.give_back_empty_slabs = &give_back_empty_slabs_then_unlock_pool<R>;
    arena.give_back_empty_slabs_of_all_pools = &give_back_empty_slabs_then_empty_slab_and_lock_pool<R>;
    void* const p = r.allocate_array<16>(1 << 20);
    arena.give_back_empty_slabs = original_give_back_empty_slabs;
    arena.give_back_empty_slabs_of_all_pools = original_give_back_empty_slabs_of_all_pools;
    fm_assert(!buffer_freed_after_wait_for_held_locks);
    fm_assert((r.num_committed_slabs<16, 16>() == 0));
    r.deallocate_array<16>(p, 1 << 20);
}

// Leaves the array's extent on the pending list, as a free during another thread's unlock can.
template<typename R>
void free_array_while_other_thread_unlocks_arena(R& r, void* p, u32 bytes)
{
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    const u32 num_allocated = arena.num_allocated_array_extents;
    atomic_store(&arena.is_locked, 1u, memory_order::relaxed);
    r.template deallocate_array<16>(p, bytes);
    atomic_store(&arena.is_locked, 0u, memory_order::relaxed);
    fm_assert(arena.first_pending_extent != (u32)-1 && arena.num_allocated_array_extents == num_allocated);
}

[[fm_noinline]] void test_decommit_pass_started_by_extents_freed_while_recommitting()
{
    constexpr u32 bytes = 1 << 20;
    constexpr slab::tunables settings{.arena_reservation_bytes = 64 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = bytes,
                                      .decommit_delay_in_passes = 1};
    using R = slab::memory_resource<void, settings>;
    R r;
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    void* const decommitted = r.allocate_array<16>(bytes);
    void* const pending = r.allocate_array<16>(bytes);
    r.deallocate_array<16>(decommitted, bytes);
    r.release_unused_memory();
    // The next allocation finds the array on the list as if it was freed while that allocation holds the lock.
    free_array_while_other_thread_unlocks_arena(r, pending, bytes);
    void* const p = r.allocate_array<16>(bytes / 2);
    fm_assert(p == decommitted);
    fm_assert(arena.net_bytes_freed_since_decommitting == 0);
    r.deallocate_array<16>(p, bytes / 2);
}

[[fm_noinline]] void test_extents_left_on_pending_list()
{
    constexpr u32 bytes = 1 << 20;
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    R r;
    const auto& arena = r.arena();
    void* const live = r.allocate_array<16>(bytes);
    free_array_while_other_thread_unlocks_arena(r, r.allocate_array<16>(bytes), bytes);
    fm_assert(r.num_allocated_buffers() == 1 && arena.first_pending_extent == (u32)-1);

    free_array_while_other_thread_unlocks_arena(r, r.allocate_array<16>(bytes), bytes);
    free_array_while_other_thread_unlocks_arena(r, live, bytes);
    r.release_unused_memory();
    fm_assert(arena.num_allocated_array_extents == 0 && arena.first_pending_extent == (u32)-1);
    fm_assert(arena.num_uncoalesced_array_extents == 0);

    // The destructor frees this one.
    free_array_while_other_thread_unlocks_arena(r, r.allocate_array<16>(bytes), bytes);
}

// A thread frees its cached buffers and slabs at exit, after its last statement.
[[fm_noinline]] void test_resource_destroyed_while_other_thread_exits()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    constexpr u32 array_bytes = 65536, max_arrays = 128;
    for (u32 round = 0; round < 3000; round++)
    {
        auto* const r = new R;
        const u32 num_arrays = 1 + round % max_arrays;
        void* arrays[max_arrays];
        for (u32 i = 0; i < num_arrays; i++)
            arrays[i] = r->allocate_array<16>(array_bytes);
        u8 has_freed_buffers = 0;
        std::thread t{[&] {
            void* buffers[256];
            for (void*& p : buffers)
                p = r->allocate<4096, 16>();
            for (void* p : buffers)
                r->deallocate<4096, 16>(p);
            atomic_store(&has_freed_buffers, u8{1}, memory_order::release);
        }};
        while (!atomic_load(&has_freed_buffers, memory_order::acquire))
            std::this_thread::yield();
        for (u32 i = 0; i < num_arrays; i++)
            r->deallocate_array<16>(arrays[i], array_bytes);
        delete r;
        t.join();
    }
}

[[fm_noinline]] void test_freed_arrays_counted_during_release_of_unused_memory()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    R r;
    u8 is_done = 0;
    run_threads<2>([&](u32 t) {
        if (t == 0)
        {
            for (u32 round = 0; round < 5000; round++)
            {
                void* arrays[8];
                for (void*& p : arrays)
                    p = r.allocate_array<16>(65536);
                for (void* p : arrays)
                    r.deallocate_array<16>(p, 65536);
                const u32 num_allocated = r.num_allocated_buffers();
                if (num_allocated)
                    fm_abort("round %u: %u freed arrays count as allocated", round, num_allocated);
            }
            atomic_store(&is_done, u8{1}, memory_order::relaxed);
        }
        else
            while (!atomic_load(&is_done, memory_order::relaxed))
                r.release_unused_memory();
    });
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
[[fm_noinline]] void test_array_freed_during_give_back()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, tunables>;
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
[[fm_noinline]] void test_arrays_freed_and_allocated_during_decommit()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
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
[[fm_noinline]] void test_adjacent_extents_decommitted_concurrently()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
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
    thread_releasing_unused_memory = std::thread{[resource] {
        static_cast<R*>(resource)->release_unused_memory();
        atomic_store(&is_unused_memory_released, u8{1}, memory_order::release);
    }};
    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    fm_assert(!atomic_load(&is_unused_memory_released, memory_order::acquire));
}

// release_unused_memory() waits until another thread's automatic decommitting puts its extents back on the lists.
[[fm_noinline]] void test_unused_memory_released_during_automatic_decommitting()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 16 << 20,
                                      .max_array_extent_bytes = 4 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = 1 << 20,
                                      .decommit_delay_in_passes = 1,
                                      .is_free_extent_decommitted_lazily = true};
    using R = slab::memory_resource<void, settings>;
    constexpr u32 bytes = 2 << 20;
    R r;
    void* arrays[4];
    for (void*& p : arrays)
        p = r.allocate_array<16>(bytes);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    // Automatic decommitting runs now and skips arrays[0], which it takes on its next run.
    r.deallocate_array<16>(arrays[0], bytes);
    fm_assert(arena.num_extents_decommitted == 0);
    arena.decommit_test_hook = [](void* resource) noexcept {
        if (!is_decommit_test_hook_called)
        {
            is_decommit_test_hook_called = true;
            release_unused_memory_on_another_thread<R>(resource);
        }
    };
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

// release_unused_memory() waits until another thread's allocation puts the rest of its free extent on a list.
[[fm_noinline]] void test_unused_memory_released_during_recommitting()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 16 << 20,
                                      .max_array_extent_bytes = 4 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::none};
    using R = slab::memory_resource<void, settings>;
    constexpr u32 bytes = 2 << 20, reused_bytes = 3 << 20;
    R r;
    void* arrays[3];
    for (void*& p : arrays)
        p = r.allocate_array<16>(bytes);
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    r.deallocate_array<16>(arrays[0], bytes);
    r.release_unused_memory();
    fm_assert(arena.num_extents_decommitted == 1);
    r.deallocate_array<16>(arrays[1], bytes);
    arena.recommit_test_hook = &release_unused_memory_on_another_thread<R>;
    is_unused_memory_released = 0;
    void* const p = r.allocate_array<16>(reused_bytes);
    fm_assert(p == arrays[0] && thread_releasing_unused_memory.joinable());
    thread_releasing_unused_memory.join();
    arena.recommit_test_hook = nullptr;
    // release_unused_memory() took the second half of arrays[1].
    fm_assert(arena.num_extents_decommitted == 2);
    r.deallocate_array<16>(p, reused_bytes);
    r.deallocate_array<16>(arrays[2], bytes);
}

const u32* lock_of_pool_giving_back_slabs = nullptr;
bool is_pool_locked_during_decommit = false;

void record_pool_lock_during_decommit(void*) noexcept
{
    is_decommit_test_hook_called = true;
    if (atomic_load(lock_of_pool_giving_back_slabs, memory_order::relaxed))
        is_pool_locked_during_decommit = true;
}

// Frees that give back slabs decommit free extents with the pool's lock released.
[[fm_noinline]] void test_slabs_given_back_decommitted_with_pool_unlocked()
{
    // With kept slabs, the frees give back too few bytes to reach a decommit pass that decommits anything.
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .max_kept_empty_owned_slab_bytes = 0, .is_empty_slab_given_back = true,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = 1 << 20,
                                      .decommit_delay_in_passes = 1};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 num_full_slabs = 10, max_buffers = 4096;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    char* buffers[max_buffers];
    u32 n = 0;
    while (a.num_committed_slabs() <= num_full_slabs)
    {
        fm_assert(n < max_buffers);
        buffers[n++] = allocate_bytes(a);
    }
    lock_of_pool_giving_back_slabs = &r.template pool_state<1024, 1, test_object<1024>>()->is_locked;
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
[[fm_noinline]] void test_slab_emptied_after_give_back()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, tunables>;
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
    free_cached_buffers(a);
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
[[fm_noinline]] void test_unused_new_slab_reclaimed()
{
    constexpr slab::tunables settings{.max_first_slab_bytes = 8 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .max_slab_bytes = 8192,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack,
                                      .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, settings>;
    R r;
    constexpr u32 num_buffers = R::template pool_constants<Size, 1>.num_buffers_in_first_slab;
    char* p[num_buffers];
    for (char*& x : p)
        x = static_cast<char*>(r.template allocate<Size, 1>());
    // Its emptied slab puts a pool on the arena's list, so allocate_extent() calls give_back_empty_slabs.
    void* const other = r.template allocate<128, 16>();
    r.template deallocate<128, 16>(other);
    free_cached_buffers(r);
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

[[fm_noinline]] void test_threads_creating_and_reclaiming_slabs()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 128 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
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

[[fm_noinline]] void test_concurrent_reclamation()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 128 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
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
        Latch first_half_done{2 * num_allocating_threads + num_trimming_threads};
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
[[fm_noinline]] void test_fitting_free_extents_at_capacity()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .max_slab_bytes = 8192,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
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
[[fm_noinline]] void test_pools_per_type_created_by_threads(std::integer_sequence<u32, I...>)
{
    using R = slab::memory_resource<void, with_pool_per_type(multi_threaded)>;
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
    tunables.max_slab_bytes = tunables.max_slab_bytes_of_uncached_buffers = 2 << 20;
    return tunables;
}

const std::array<u32, 6>& sparse_pool_type_indexes()
{
    static const std::array<u32, 6> indexes = [] {
        using R = slab::memory_resource<void, with_2_mib_slab_limit(single_threaded, slab::buffer_source::slabs)>;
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
[[fm_noinline]] void test_sparse_pool_pointers(std::integer_sequence<u32, I...>)
{
    using R = slab::memory_resource<void, with_2_mib_slab_limit(Model, Source)>;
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
[[fm_noinline]] void test_large_array_deallocated_during_first_slab_creation()
{
    constexpr slab::tunables settings{.arena_reservation_bytes = 1 << 20,
                                       .max_first_slab_bytes = 8192,
                                       .max_array_extent_bytes = 8192,
                                       .bytes_until_superpages = slab::tunables::no_superpages,
                                       .thread_model = Model, .max_slab_bytes = 8192,
                                       .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, settings>;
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

[[fm_noinline]] void test_pool_per_type_indexes_assigned_by_racing_threads()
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
[[fm_noinline]] void test_concurrent_maintenance()
{
    constexpr slab::tunables settings{.bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<void, settings>;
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
                        // The count includes buffers in the allocating thread's bin.
                        fm_assert((r.template num_allocated_buffers<Size, 16>() <=
                                   n + slab::detail::max_thread_cache_buffers));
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

[[fm_noinline]] void test_threads_creating_slabs_past_bytes_until_superpages()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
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
[[fm_noinline]] void test_operator_new_large_buffers()
{
    constexpr slab::tunables tunables{.max_array_extent_bytes = 65536,
                                      .thread_model = Model, .max_slab_bytes = 8192,
                                      .buffer_source = slab::buffer_source::operator_new};
    using R = slab::memory_resource<void, tunables>;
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
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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
    // Every test is [[fm_noinline]] for the reason given in slab-allocator-tests.hpp.
    test_first_slab_sizes<single_threaded>(std::make_integer_sequence<u32, 7>{});
    test_first_slab_sizes<multi_threaded>(std::make_integer_sequence<u32, 7>{});
    test_32_bit_arena_capacity();
    test_repeated_deallocation();
    test_batches_after_deallocation<single_threaded>();
    test_batches_after_deallocation<multi_threaded>();
    test_shuffled_frees_in_4096_buffer_slabs();
    test_only_freed_buffers_poisoned_and_reused();
    test_lock_free_poisoning<without_guard_pages(multi_threaded)>();
    test_live_bytes_with_deallocating_threads<without_guard_pages(multi_threaded)>();
    test_one_allocating_thread<without_guard_pages(multi_threaded)>();
    test_one_allocating_thread<with_8_kib_slabs(multi_threaded, true)>();
    test_multi_threaded<slab::memory_resource<void, without_guard_pages(multi_threaded)>>();
    test_multi_threaded<slab::memory_resource<void, with_8_kib_slabs(multi_threaded, true)>>();
    test_remote_deallocation_collected_when_slab_runs_out();
    test_full_slab_claimed_by_deallocating_thread();
    test_buffers_of_several_slabs_freed_by_other_thread(false);
    test_buffers_of_several_slabs_freed_by_other_thread(true);
    test_slab_claimed_during_remote_deallocation();
    test_remote_deallocations_delayed_until_cached_buffers_freed();
    // The freeing thread frees into the owner's current slab, racing the owner giving it up once full.
    test_one_allocating_thread<with_8_kib_slabs(multi_threaded, true), 1, 13>();
    test_owned_slabs_abandoned_at_thread_exit();
    test_slab_emptied_by_remote_deallocations_given_back();
    test_slab_emptied_after_allocating_thread_released_memory();
    test_slabs_of_deallocating_threads_reused_by_allocating_thread<1>();
    test_slabs_of_deallocating_threads_reused_by_allocating_thread<2>();
    test_thread_cache_bins_deleted_at_resource_destruction();
    test_bin_created_while_exiting_thread_waits_for_pool();
    test_owned_slabs_abandoned_at_resource_destruction();
    test_empty_owned_slabs_kept_up_to_limit();
    test_slabs_emptied_in_address_order<16>();
    test_slabs_emptied_in_address_order<1024>();
    test_slabs_emptied_in_address_order<5120>();
    test_random_runs_freed_from_sizes(
        std::integer_sequence<u32, 16, 48, 336, 640, 1024, 2336, 3264, 5120, 8192>{});
    test_full_reservation_emptying_bins_of_other_pools(std::integer_sequence<u32, 16, 640, 5120, 8192>{});
    test_arrays_freed_by_other_thread_with_thread_owned_slabs();
    test_thread_cache_buffers_freed_at_thread_exit<without_guard_pages(multi_threaded)>();
    test_thread_cache_buffers_freed_at_resource_destruction<without_guard_pages(multi_threaded)>();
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
    test_deallocating_while_allocating<with_8_kib_slabs(multi_threaded, true)>();
    test_deallocating_while_allocating<with_8_kib_slabs(multi_threaded, false)>();
    test_random_replacement_in_large_pool<64>();
    test_random_replacement_in_large_pool<1024>();
    test_guard_pages_with_deallocating_threads();
    test_slabs_emptied_by_another_thread_given_back<multi_threaded>();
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
    test_arrays_of_many_sizes_swapped_between_threads();
    test_array_freed_during_give_back<multi_threaded>();
#ifndef FM_NO_DEBUG3
    test_arrays_freed_and_allocated_during_decommit();
    test_adjacent_extents_decommitted_concurrently();
    test_unused_memory_released_during_automatic_decommitting();
    test_unused_memory_released_during_recommitting();
    test_slabs_given_back_decommitted_with_pool_unlocked();
#endif
    test_slab_emptied_after_give_back<multi_threaded>();
    test_unused_new_slab_reclaimed<multi_threaded, false, 1024>();
    test_unused_new_slab_reclaimed<multi_threaded, true, 1024>();
    test_unused_new_slab_reclaimed<multi_threaded, false, 16>();
    test_unused_new_slab_reclaimed<multi_threaded, true, 16>();
    test_committed_slab_count_during_creation();
    test_full_reservation_creating_slabs_in_each_others_pools();
    test_full_reservation_reclaiming_slab_of_locked_pool();
    test_release_unused_memory_giving_back_slab_of_locked_pool();
    test_full_reservation_taking_extent_freed_while_arena_locked();
    test_full_reservation_reclaiming_slab_emptied_after_wait_for_held_locks();
    test_decommit_pass_started_by_extents_freed_while_recommitting();
    test_extents_left_on_pending_list();
    test_resource_destroyed_while_other_thread_exits();
    test_freed_arrays_counted_during_release_of_unused_memory();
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
