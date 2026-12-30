#pragma once
#include "compat/thread-pool.hpp"
#include <chrono>
#include <string>
#include <vector>
#include <benchmark/benchmark.h>

namespace floormat {

std::vector<u32> allowed_cpus();
void set_current_thread_affinity(const std::vector<u32>& cpus);
void burn_cpu_for(std::chrono::nanoseconds duration);
double to_seconds(std::chrono::steady_clock::duration t);
u64 to_nanoseconds(std::chrono::steady_clock::duration t);
// Sorts times_ns.
void set_time_counters(benchmark::State& state, std::vector<u64>& times_ns, const std::string& name_prefix = "");

// Runs fn(pool). On Windows and Linux, the calling thread runs on the lowest allowed logical processor and
// worker i on the i-th one after it, and the calling thread may use all of them again afterwards.
template<typename F>
void run_on_pinned_pool(benchmark::State& state, thread_pool_options options, F&& fn)
{
    const std::vector<u32> cpus = allowed_cpus();
    if (cpus.size() < options.num_threads)
        state.SkipWithError("the process may run on fewer logical processors than the pool has threads");
    else
    {
        set_current_thread_affinity({cpus[0]});
        options.start_handler = [&cpus](u32 worker_index) noexcept {
            set_current_thread_affinity({cpus[worker_index]});
        };
        {
            ThreadPool pool{move(options)};
            fn(pool);
        }
        set_current_thread_affinity(cpus);
    }
}

} // namespace floormat
