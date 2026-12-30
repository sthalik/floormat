#include "pinned-thread-pool.hpp"
#include "compat/assert.hpp"
#include "compat/stl/algorithm/sort.hpp"
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elifdef __linux__
#include <sched.h>
#endif

namespace floormat {

using std::chrono::steady_clock;

// compat/cpu-topology.hpp's set_current_thread_affinity and process_affinity_mask will replace these two.
std::vector<u32> allowed_cpus()
{
    std::vector<u32> cpus;
#ifdef _WIN32
    DWORD_PTR process_mask = 0, system_mask = 0;
    fm_assert(GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask));
    for (u32 i = 0; i < sizeof(process_mask) * 8; ++i)
        if (process_mask >> i & 1)
            cpus.push_back(i);
#elifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    fm_assert(sched_getaffinity(0, sizeof(set), &set) == 0);
    for (u32 i = 0; i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, &set))
            cpus.push_back(i);
#else
    for (u32 i = 0; i < std::thread::hardware_concurrency(); ++i)
        cpus.push_back(i);
#endif
    return cpus;
}

void set_current_thread_affinity(const std::vector<u32>& cpus)
{
#ifdef _WIN32
    DWORD_PTR mask = 0;
    for (u32 i : cpus)
        mask |= DWORD_PTR{1} << i;
    fm_assert(SetThreadAffinityMask(GetCurrentThread(), mask));
#elifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    for (u32 i : cpus)
        CPU_SET(i, &set);
    fm_assert(sched_setaffinity(0, sizeof(set), &set) == 0);
#else
    (void)cpus;
#endif
}

void burn_cpu_for(std::chrono::nanoseconds duration)
{
    const auto deadline = steady_clock::now() + duration;
    while (steady_clock::now() < deadline)
    {
    }
}

double to_seconds(steady_clock::duration t)
{
    return std::chrono::duration<double>(t).count();
}

u64 to_nanoseconds(steady_clock::duration t)
{
    return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(t).count();
}

void set_time_counters(benchmark::State& state, std::vector<u64>& times_ns, const std::string& name_prefix)
{
    if (times_ns.empty())
        return;
    std::sort(times_ns.begin(), times_ns.end());
    const usize n = times_ns.size();
    state.counters[name_prefix + "min_ns"] = (double)times_ns[0];
    state.counters[name_prefix + "median_ns"] = (double)times_ns[n / 2];
    state.counters[name_prefix + "p99_ns"] = (double)times_ns[(n * 99 + 99) / 100 - 1];
    state.counters[name_prefix + "max_ns"] = (double)times_ns[n - 1];
}

} // namespace floormat
