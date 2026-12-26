#pragma once
#include "compat/assert.hpp"
#include "compat/atomic.hpp"
#include "compat/stl/chrono.hpp"
#include "compat/stl/thread.hpp"

namespace floormat {

// Runs fn(progress) on a thread of its own and aborts when progress stays unchanged for 10 s, so that a
// hang fails the test.
template<typename F>
void run_with_progress_deadline(const char* name, F&& fn)
{
    using namespace std::chrono_literals;
    using std::chrono::steady_clock;
    volatile u32 progress = 0;
    volatile u8 done = 0;
    std::thread t{[&] {
        fn(progress);
        atomic_store(&done, u8{1}, memory_order::relaxed);
    }};
    u32 last_progress = 0;
    auto deadline = steady_clock::now() + 10s;
    while (!atomic_load(&done, memory_order::relaxed))
    {
        u32 p = atomic_load(&progress, memory_order::relaxed);
        if (p != last_progress)
        {
            last_progress = p;
            deadline = steady_clock::now() + 10s;
        }
        else if (steady_clock::now() >= deadline)
            fm_abort("%s: no progress for 10 s at %u", name, (unsigned)p);
        std::this_thread::yield();
    }
    t.join();
}

} // namespace floormat
