#include "app.hpp"
#include "compat/thread-id.hpp"
#include "compat/stl/thread.hpp"

namespace floormat {

void Test::test_thread_id()
{
    const u64 main_thread_id = curthread_id();
    fm_assert(main_thread_id != 0);
    fm_assert(curthread_id() == main_thread_id);

    constexpr u32 num_threads = 8;
    volatile u32 num_threads_run = 0;
    u64 last_id = main_thread_id;

    for (auto i = 0u; i < num_threads; i++)
    {
        u64 id = 0;
        std::thread([&] {
            num_threads_run = num_threads_run + 1;
            id = curthread_id();
        }).join();
        fm_assert(id > last_id);
        last_id = id;
    }
    fm_assert(num_threads_run == num_threads);
}

} // namespace floormat
