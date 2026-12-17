#include "app.hpp"
#include "compat/atomic.hpp"
#include "compat/atomic-wrapper.hpp"
#include "compat/atomic-flag-wrapper.hpp"
#include "compat/defs.hpp"
#include "compat/limits.hpp"
#include "compat/stl/thread.hpp"
#include <array>
#include <latch>

namespace floormat {

namespace {

constexpr int num_threads = 128;

template<typename F>
void run_threads(int count, F&& fn)
{
    std::latch start_gun(count);
    std::array<std::thread, num_threads> threads;
    fm_assert(count <= num_threads);

    for (int i = 0; i < count; ++i)
        threads[(u32)i] = std::thread([&, i] {
            start_gun.arrive_and_wait();
            fn(i);
        });
    for (int i = 0; i < count; ++i)
        threads[(u32)i].join();
}

template<typename T>
void test_semantics()
{
    using limits = limits<T>;
    volatile T x = 0;

    atomic_store(&x, 42);
    fm_assert(atomic_load(&x) == 42);
    atomic_store(&x, 43, memory_order::release);
    fm_assert(atomic_load(&x, memory_order::acquire) == 43);
    atomic_store(&x, 44, memory_order::relaxed);
    fm_assert(atomic_load(&x, memory_order::relaxed) == 44);

    fm_assert(atomic_exchange(&x, 5) == 44);
    fm_assert(atomic_load(&x) == 5);

    T expected = 5;
    fm_assert(atomic_compare_exchange(&x, expected, 6));
    fm_assert(expected == 5);
    fm_assert(atomic_load(&x) == 6);

    expected = 7;
    fm_assert(!atomic_compare_exchange(&x, expected, 8, memory_order::acq_rel));
    fm_assert(expected == 6);
    fm_assert(atomic_load(&x) == 6);

    expected = 6;
    while (!atomic_compare_exchange_weak(&x, expected, 9, memory_order::release))
        fm_assert(expected == 6);
    fm_assert(atomic_load(&x) == 9);

    fm_assert(atomic_fetch_add(&x, 3) == 9);
    fm_assert(atomic_fetch_sub(&x, 2) == 12);
    fm_assert(atomic_load(&x) == 10);

    atomic_store(&x, limits::max);
    fm_assert(atomic_fetch_add(&x, 1) == limits::max);
    fm_assert(atomic_load(&x) == limits::min);
    fm_assert(atomic_fetch_sub(&x, 1) == limits::min);
    fm_assert(atomic_load(&x) == limits::max);

    atomic_store(&x, 0b1100);
    fm_assert(atomic_fetch_and(&x, 0b1010) == 0b1100);
    fm_assert(atomic_load(&x) == 0b1000);
    fm_assert(atomic_fetch_or(&x, 0b0011) == 0b1000);
    fm_assert(atomic_load(&x) == 0b1011);
    fm_assert(atomic_fetch_xor(&x, 0b1111) == 0b1011);
    fm_assert(atomic_load(&x) == 0b0100);

    // non-volatile storage binds too
    T y = 1;
    fm_assert(atomic_exchange(&y, 2) == 1);
    fm_assert(atomic_load(&y) == 2);
}

void test_void_pointer_semantics()
{
    int a = 0, b = 0, c = 0;
    void* volatile x = nullptr;

    atomic_store(&x, &a);
    fm_assert(atomic_load(&x) == &a);
    atomic_store(&x, &b, memory_order::release);
    fm_assert(atomic_load(&x, memory_order::acquire) == &b);

    fm_assert(atomic_exchange(&x, &c) == &b);
    fm_assert(atomic_load(&x, memory_order::relaxed) == &c);

    void* expected = &c;
    fm_assert(atomic_compare_exchange(&x, expected, &a));
    fm_assert(expected == &c);
    fm_assert(atomic_load(&x) == &a);

    expected = &b;
    fm_assert(!atomic_compare_exchange(&x, expected, &c, memory_order::acq_rel));
    fm_assert(expected == &a);

    expected = &a;
    while (!atomic_compare_exchange_weak(&x, expected, nullptr, memory_order::release))
        fm_assert(expected == &a);
    fm_assert(atomic_load(&x) == nullptr);
}

void test_fence()
{
    atomic_thread_fence(memory_order::relaxed);
    atomic_thread_fence(memory_order::acquire);
    atomic_thread_fence(memory_order::release);
    atomic_thread_fence(memory_order::acq_rel);
    atomic_thread_fence(memory_order::seq_cst);
    cpu_relax();
}

constexpr int iterations = 10'000;

void test_fetch_add_contention()
{
    volatile i32 counter = 0;
    run_threads(num_threads, [&](int) {
        for (int j = 0; j < iterations; ++j)
            atomic_fetch_add(&counter, 1, memory_order::relaxed);
    });
    fm_assert(atomic_load(&counter) == num_threads * iterations);
}

void test_cas_contention()
{
    volatile u64 counter = 0;
    run_threads(num_threads, [&](int) {
        for (int j = 0; j < iterations; ++j)
        {
            u64 expected = atomic_load(&counter, memory_order::relaxed);
            while (!atomic_compare_exchange_weak(&counter, expected, expected + 1, memory_order::relaxed))
                cpu_relax();
        }
    });
    fm_assert(atomic_load(&counter) == u64{num_threads} * iterations);
}

void test_fetch_sub_contention()
{
    volatile i64 counter = i64{num_threads} * iterations;
    run_threads(num_threads, [&](int) {
        for (int j = 0; j < iterations; ++j)
            atomic_fetch_sub(&counter, 1, memory_order::acq_rel);
    });
    fm_assert(atomic_load(&counter) == 0);
}

void test_bitwise_contention()
{
    // Each thread owns one bit and flips it repeatedly. A non-atomic RMW
    // loses other threads' flips, which shows up as a wrong owned bit.
    volatile u64 bits = 0;
    run_threads(64, [&](int i) {
        const u64 bit = u64{1} << i;
        for (int j = 0; j < iterations; ++j)
        {
            fm_assert(!(atomic_fetch_or(&bits, bit) & bit));
            fm_assert(atomic_fetch_and(&bits, ~bit) & bit);
            fm_assert(!(atomic_fetch_xor(&bits, bit) & bit));
            fm_assert(atomic_fetch_xor(&bits, bit) & bit);
        }
        atomic_fetch_or(&bits, bit);
    });
    fm_assert(atomic_load(&bits) == ~u64{0});
}

void test_release_acquire()
{
    constexpr int rounds = 10'000;
    int payload = 0;           // not atomic, published by the flag
    volatile u8 turn = 0; // 0: producer's turn, 1: consumer's turn

    run_threads(2, [&](int i) {
        if (i == 0)
            for (int r = 1; r <= rounds; ++r)
            {
                while (atomic_load(&turn, memory_order::acquire) != 0)
                    std::this_thread::yield();
                payload = r;
                atomic_store(&turn, 1, memory_order::release);
            }
        else
            for (int r = 1; r <= rounds; ++r)
            {
                while (atomic_load(&turn, memory_order::acquire) != 1)
                    std::this_thread::yield();
                fm_assert(payload == r);
                atomic_store(&turn, 0, memory_order::release);
            }
    });
    fm_assert(payload == rounds);
}

template<typename T>
void test_wrapper_semantics()
{
    Atomic<T> x;
    fm_assert(x.load() == 0);
    x.store(10, memory_order::release);
    fm_assert(x.load(memory_order::acquire) == 10);
    fm_assert(x.exchange(11) == 10);

    T expected = 11;
    fm_assert(x.compare_exchange_strong(expected, 12));
    expected = 0;
    fm_assert(!x.compare_exchange_strong(expected, 13));
    fm_assert(expected == 12);
    expected = 12;
    while (!x.compare_exchange_weak(expected, 14))
        fm_assert(expected == 12);

    fm_assert(x.fetch_add(2) == 14);
    fm_assert(x.fetch_sub(4) == 16);
    fm_assert(x.fetch_and(0b1010) == 12);
    fm_assert(x.fetch_or(0b0101) == 0b1000);
    fm_assert(x.fetch_xor(0b1111) == 0b1101);
    fm_assert(x.load() == 0b0010);

    Atomic<T> y{42};
    fm_assert(y.load(memory_order::relaxed) == 42);
}

void test_atomic_flag()
{
    AtomicFlag f;
    fm_assert(!f.test());
    fm_assert(!f.test_and_set());
    fm_assert(f.test());
    fm_assert(f.test_and_set());
    f.clear();
    fm_assert(!f.test(memory_order::relaxed));
}

void test_wrapper_contention()
{
    Atomic<i32> counter;
    run_threads(num_threads, [&](int) {
        for (int j = 0; j < iterations; ++j)
            counter.fetch_add(1, memory_order::relaxed);
    });
    fm_assert(counter.load() == num_threads * iterations);
}

void test_atomic_flag_contention()
{
    AtomicFlag lock;
    int counter = 0; // not atomic, guarded by the flag
    run_threads(num_threads, [&](int) {
        for (int j = 0; j < iterations; ++j)
        {
            // Under TSan, spinning waiters made this test 100 times slower than yielding ones.
            while (lock.test_and_set(memory_order::acquire))
                while (lock.test(memory_order::relaxed))
#if fm_TSAN
                    std::this_thread::yield();
#else
                    cpu_relax();
#endif
            counter++;
            lock.clear(memory_order::release);
        }
    });
    fm_assert(counter == num_threads * iterations);
}

} // namespace

void Test::test_atomic()
{
    test_semantics<i8>();
    test_semantics<u8>();
    test_semantics<i16>();
    test_semantics<u16>();
    test_semantics<i32>();
    test_semantics<u32>();
    test_semantics<i64>();
    test_semantics<u64>();
    test_void_pointer_semantics();
    test_fence();

    test_fetch_add_contention();
    test_cas_contention();
    test_fetch_sub_contention();
    test_bitwise_contention();
    test_release_acquire();

    test_wrapper_semantics<i8>();
    test_wrapper_semantics<u8>();
    test_wrapper_semantics<i16>();
    test_wrapper_semantics<u16>();
    test_wrapper_semantics<i32>();
    test_wrapper_semantics<u32>();
    test_wrapper_semantics<i64>();
    test_wrapper_semantics<u64>();
    test_atomic_flag();
    test_wrapper_contention();
    test_atomic_flag_contention();
}

} // namespace floormat
