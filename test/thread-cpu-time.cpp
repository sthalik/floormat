#include "thread-cpu-time.hpp"
#include "compat/atomic.hpp"
#include "compat/stl/chrono.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace floormat::Test {

using namespace std::chrono_literals;
using std::chrono::steady_clock;

u64 thread_cpu_time()
{
#ifdef _WIN32
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
#else
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (u64)ts.tv_sec * 1'000'000'000u + (u64)ts.tv_nsec;
#endif
}

double cpu_time_rate()
{
    double rate = 0;
    for (u32 i = 0; i < 3; ++i)
    {
        auto t0 = steady_clock::now();
        auto c0 = thread_cpu_time();
        while (steady_clock::now() - t0 < 10ms)
            cpu_relax();
        auto c1 = thread_cpu_time();
        double r = (double)(c1 - c0) / std::chrono::duration<double>(steady_clock::now() - t0).count();
        if (r > rate)
            rate = r;
    }
    return rate;
}

} // namespace floormat::Test
