#include "thread-id.hpp"
#include "atomic.hpp"

namespace floormat {

namespace {

constinit volatile u64 last_assigned_thread_id = 0;

} // namespace

u64 curthread_id() noexcept
{
    thread_local const u64 id = atomic_fetch_add(&last_assigned_thread_id, u64{1}, memory_order::relaxed) + 1;
    return id;
}

} // namespace floormat
