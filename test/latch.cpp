#include "app.hpp"
#include "compat/atomic.hpp"
#include "compat/enumerate.hpp"
#include "compat/latch.hpp"
#include "compat/stl/chrono.hpp"
#include "compat/stl/thread.hpp"
#include <array>
#include <cr/Array.h>

namespace floormat {

namespace {

using namespace std::chrono_literals;
using std::chrono::steady_clock;

template<u32 N, typename F>
void run_threads(F&& fn)
{
    std::array<std::thread, N> threads;
    for (auto& [i, t] : enumerate(threads))
        t = std::thread([&, i] { fn((u32)i); });
    for (auto& t : threads)
        t.join();
}

void test_single_threaded()
{
    Latch open{0};
    fm_assert(open.try_wait());
    open.wait();
    open.count_down(0);
    open.arrive_and_wait(0);

    Latch a{7};
    a.count_down(3);
    a.count_down(0);
    fm_assert(!a.try_wait());
    a.count_down(3);
    fm_assert(!a.try_wait());
    a.count_down();
    fm_assert(a.try_wait());
    a.wait();

    Latch b{5};
    b.count_down(2);
    b.arrive_and_wait(3);
    fm_assert(b.try_wait());
}

// A lost wake-up fails the deadline instead of hanging the test.
template<u32 num_waiters>
void test_waking_sleeping_threads()
{
    for (u32 round = 0; round < 10; round++)
    {
        Latch l{2};
        volatile u32 num_woken = 0;
        std::thread waker{[&] {
            std::this_thread::sleep_for(2ms);
            l.count_down();
            std::this_thread::sleep_for(2ms);
            fm_assert(atomic_load(&num_woken, memory_order::relaxed) == 0);
            l.count_down();
            const auto deadline = steady_clock::now() + 10s;
            while (atomic_load(&num_woken, memory_order::relaxed) != num_waiters)
            {
                fm_assert(steady_clock::now() < deadline);
                std::this_thread::yield();
            }
        }};
        run_threads<num_waiters>([&](u32) {
            l.wait();
            atomic_fetch_add(&num_woken, 1u, memory_order::relaxed);
        });
        waker.join();
    }
}

template<u32 num_threads>
struct handover
{
    Latch is_written{num_threads};
    u32 values[num_threads]{};
};

// ThreadSanitizer reports the plain reads and writes of `values` unless the latch orders them.
template<u32 num_threads>
void test_handing_data_over()
{
    auto handovers = Array<handover<num_threads>>{ValueInit, 5000};
    run_threads<num_threads>([&](u32 t) {
        for (u32 k = 0; k < handovers.size(); k++)
        {
            auto& [is_written, values] = handovers[k];
            values[t] = k * 31 + t + 1;
            is_written.arrive_and_wait();
            for (u32 i = 0; i < num_threads; i++)
                fm_assert(values[i] == k * 31 + i + 1);
        }
    });
}

// ASan and ThreadSanitizer report count_down() if it reads the latch after letting wait() return.
void test_destroying_after_wait()
{
    constexpr u32 rounds = 5000;
    void* volatile shared = nullptr;
    run_threads<2>([&](u32 t) {
        for (u32 k = 0; k < rounds; k++)
            if (t == 0)
            {
                auto* l = new Latch{1};
                atomic_store(&shared, l, memory_order::release);
                l->wait();
                delete l;
            }
            else
            {
                void* l;
                while (!(l = atomic_exchange(&shared, nullptr, memory_order::acquire)))
                    std::this_thread::yield();
                static_cast<Latch*>(l)->count_down();
            }
    });
}

} // namespace

void Test::test_latch()
{
    test_single_threaded();
    test_waking_sleeping_threads<1>();
    test_waking_sleeping_threads<5>();
    test_handing_data_over<2>();
    test_handing_data_over<3>();
    test_destroying_after_wait();
}

} // namespace floormat
