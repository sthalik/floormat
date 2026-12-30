#include "latch.hpp"
#include "assert.hpp"
#include "atomic.hpp"
#include "stl/thread.hpp"

namespace floormat {

namespace {

constexpr u32 waiter_bit = 1;

// Same as in libstdc++ 16.2.
constexpr u32 max_loads_before_sleeping = 16, num_cpu_relax_calls = 12;

} // namespace

Latch::Latch(u32 count) noexcept: _count_and_waiter_bit{count * 2}
{
    fm_assert(count <= (u32)-1 / 2);
}

void Latch::count_down(u32 n) noexcept
{
    u32 old = atomic_fetch_sub(&_count_and_waiter_bit, n * 2, memory_order::release);
    fm_assert(old / 2 >= n);
    if (old == (n * 2 | waiter_bit))
        atomic_notify_all(&_count_and_waiter_bit);
}

bool Latch::try_wait() const noexcept
{
    return atomic_load(&_count_and_waiter_bit, memory_order::acquire) / 2 == 0;
}

void Latch::wait() noexcept
{
    for (u32 i = 0; i < max_loads_before_sleeping; i++)
    {
        if (try_wait())
            return;
        if (i < num_cpu_relax_calls)
            cpu_relax();
        else
            std::this_thread::yield();
    }

    u32 value = atomic_fetch_or(&_count_and_waiter_bit, waiter_bit, memory_order::acquire) | waiter_bit;
    while (value != waiter_bit)
    {
        atomic_wait(&_count_and_waiter_bit, value, memory_order::acquire);
        value = atomic_load(&_count_and_waiter_bit, memory_order::acquire);
    }
}

void Latch::arrive_and_wait(u32 n) noexcept
{
    // Acquire because the last thread to arrive returns without calling wait().
    u32 old = atomic_fetch_sub(&_count_and_waiter_bit, n * 2, memory_order::acq_rel);
    fm_assert(old / 2 >= n);
    if (old / 2 != n)
        wait();
    else if (old & waiter_bit)
        atomic_notify_all(&_count_and_waiter_bit);
}

} // namespace floormat
