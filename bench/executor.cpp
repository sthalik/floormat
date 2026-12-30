#include "pinned-thread-pool.hpp"
#include "compat/assert.hpp"
#include "compat/atomic.hpp"
#include "compat/executor.hpp"
#include <cr/Array.h>

namespace floormat {

namespace {

using namespace std::chrono_literals;
using std::chrono::steady_clock;

template<typename T> void time_parallel_for_without_job(benchmark::State& state, T& x)
{
    const auto job_time = std::chrono::microseconds{state.range(0)};
    const auto pause = std::chrono::microseconds{state.range(1)};
    std::vector<u64> times_ns;
    times_ns.reserve((usize)state.max_iterations);
    for (auto _ : state)
    {
        burn_cpu_for(pause);
        const auto t0 = steady_clock::now();
        x.parallel_for(2, 1, [&](u32, u32, auto&&) noexcept {
            if (job_time != 0us)
                burn_cpu_for(job_time);
        });
        const auto t = steady_clock::now() - t0 - job_time;
        state.SetIterationTime(to_seconds(t));
        times_ns.push_back(to_nanoseconds(t));
    }
    set_time_counters(state, times_ns);
}

void ThreadPool_ParallelFor(benchmark::State& state)
{
    run_on_pinned_pool(state, {.num_threads = 2}, [&](ThreadPool& pool) {
        time_parallel_for_without_job(state, pool);
    });
}

void Executor_ParallelFor(benchmark::State& state)
{
    run_on_pinned_pool(state, {.num_threads = 2}, [&](ThreadPool& pool) {
        Executor executor{pool};
        time_parallel_for_without_job(state, executor);
    });
}

void set_parallel_for_arguments(benchmark::Benchmark* b)
{
    b->ArgsProduct({{0, 20}, {0, 100}})
     ->ArgNames({"job_us", "pause_us"})
     ->UseManualTime()
     ->Iterations(2000)
     ->Unit(benchmark::kMicrosecond);
}
BENCHMARK(ThreadPool_ParallelFor)->Apply(set_parallel_for_arguments);
BENCHMARK(Executor_ParallelFor)->Apply(set_parallel_for_arguments);

// start_delay is from the call to the job's start on the worker, return_delay from its end to the call's return.
void ThreadPool_JobOnWorker(benchmark::State& state)
{
    const auto pause = std::chrono::microseconds{state.range(0)};
    run_on_pinned_pool(state, {.num_threads = 2, .is_caller_running_jobs = false}, [&](ThreadPool& pool) {
        std::vector<u64> start_delays_ns, return_delays_ns;
        start_delays_ns.reserve((usize)state.max_iterations);
        return_delays_ns.reserve((usize)state.max_iterations);
        for (auto _ : state)
        {
            burn_cpu_for(pause);
            steady_clock::time_point job_start, job_end;
            const auto call_start = steady_clock::now();
            pool.parallel_for(1, 1, [&](u32, u32, u32) noexcept {
                job_start = steady_clock::now();
                burn_cpu_for(20us);
                job_end = steady_clock::now();
            });
            const auto call_end = steady_clock::now();
            state.SetIterationTime(to_seconds(call_end - call_start));
            start_delays_ns.push_back(to_nanoseconds(job_start - call_start));
            return_delays_ns.push_back(to_nanoseconds(call_end - job_end));
        }
        set_time_counters(state, start_delays_ns, "start_delay_");
        set_time_counters(state, return_delays_ns, "return_delay_");
    });
}
BENCHMARK(ThreadPool_JobOnWorker)
    ->ArgName("pause_us")
    ->Arg(0)->Arg(100)
    ->UseManualTime()
    ->Iterations(2000)
    ->Unit(benchmark::kMicrosecond);

constexpr u32 num_rounds_per_phase = 1000;

struct alignas(64) grid_record final
{
    task build_task;
    volatile u32 is_dirty = 0;
};

struct idle_task_rounds final
{
    Array<grid_record> grids;
    steady_clock::time_point end_time;
    u32 num_rounds_left = 0;
    u32 random_state = 2463534242u;

    explicit idle_task_rounds(usize num_grids): grids{ValueInit, num_grids} {}

    grid_record& random_grid() noexcept
    {
        u32& x = random_state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        return grids[(usize)((u64)x * grids.size() >> 32)];
    }

    void run_rounds_without_continue_after() noexcept
    {
        for (; num_rounds_left != 0; --num_rounds_left)
            fm_assert(!atomic_load(&random_grid().is_dirty, memory_order::acquire));
        end_time = steady_clock::now();
    }

    void run_round(ExecutorThread& thread) noexcept
    {
        if (num_rounds_left == 0)
            end_time = steady_clock::now();
        else
        {
            --num_rounds_left;
            grid_record& grid = random_grid();
            fm_assert(!atomic_load(&grid.is_dirty, memory_order::acquire));
            thread.continue_after({grid.build_task}, [this](ExecutorThread& th) noexcept { run_round(th); });
        }
    }
};

void Executor_ContinueAfterIdleTask(benchmark::State& state)
{
    const bool is_calling_continue_after = state.range(1) != 0;
    run_on_pinned_pool(state, {.num_threads = 2}, [&](ThreadPool& pool) {
        Executor executor{pool};
        idle_task_rounds rounds{(usize)state.range(0)};
        std::vector<u64> times_ns;
        times_ns.reserve((usize)state.max_iterations);
        for (auto _ : state)
        {
            rounds.num_rounds_left = num_rounds_per_phase;
            steady_clock::time_point start_time;
            executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
                start_time = steady_clock::now();
                if (is_calling_continue_after)
                    rounds.run_round(thread);
                else
                    rounds.run_rounds_without_continue_after();
            });
            const auto t = rounds.end_time - start_time;
            state.SetIterationTime(to_seconds(t));
            times_ns.push_back(to_nanoseconds(t));
        }
        set_time_counters(state, times_ns);
        state.counters["rounds"] = num_rounds_per_phase;
    });
}
BENCHMARK(Executor_ContinueAfterIdleTask)
    // 131072 records take 16 MiB, and an i5-7600's L3 cache holds 6 MiB.
    ->ArgsProduct({{1, 131072}, {0, 1}})
    ->ArgNames({"grids", "continue_after"})
    ->UseManualTime()
    ->Iterations(2000)
    ->Unit(benchmark::kMicrosecond);

struct queued_task_rounds final
{
    task dependency;
    steady_clock::time_point end_time;
    u32 num_rounds_left = 0;

    void run_round(ExecutorThread& thread) noexcept
    {
        if (num_rounds_left == 0)
            end_time = steady_clock::now();
        else
        {
            --num_rounds_left;
            thread.queue_task(dependency, [](ExecutorThread&) noexcept {});
            thread.continue_after({dependency}, [this](ExecutorThread& th) noexcept { run_round(th); });
        }
    }
};

void Executor_ContinueAfterQueuedTask(benchmark::State& state)
{
    run_on_pinned_pool(state, {.num_threads = (u32)state.range(0)}, [&](ThreadPool& pool) {
        Executor executor{pool};
        queued_task_rounds rounds;
        std::vector<u64> times_ns;
        times_ns.reserve((usize)state.max_iterations);
        for (auto _ : state)
        {
            rounds.num_rounds_left = num_rounds_per_phase;
            steady_clock::time_point start_time;
            executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
                start_time = steady_clock::now();
                rounds.run_round(thread);
            });
            const auto t = rounds.end_time - start_time;
            state.SetIterationTime(to_seconds(t));
            times_ns.push_back(to_nanoseconds(t));
        }
        set_time_counters(state, times_ns);
        state.counters["rounds"] = num_rounds_per_phase;
    });
}
BENCHMARK(Executor_ContinueAfterQueuedTask)
    ->ArgName("threads")
    ->Arg(1)->Arg(2)
    ->UseManualTime()
    ->Iterations(200)
    ->Unit(benchmark::kMicrosecond);

struct running_task_rounds final
{
    std::chrono::microseconds pause;
    task dependency;
    volatile u32 is_dependency_running = 0;
    steady_clock::time_point queue_time, dependency_start, dependency_end;
    std::vector<u64> start_delays_ns, continue_delays_ns;
    u64 num_continued_by_same_thread = 0;
    u32 dependency_worker_index = 0;
    u32 num_rounds_left = 0;

    explicit running_task_rounds(std::chrono::microseconds pause): pause{pause} {}

    void run_round(ExecutorThread& thread) noexcept
    {
        if (num_rounds_left != 0)
        {
            --num_rounds_left;
            burn_cpu_for(pause);
            atomic_store(&is_dependency_running, 0u, memory_order::relaxed);
            queue_time = steady_clock::now();
            thread.queue_task(dependency, [this](ExecutorThread& th) noexcept {
                dependency_start = steady_clock::now();
                dependency_worker_index = th.worker_index();
                atomic_store(&is_dependency_running, 1u, memory_order::release);
                burn_cpu_for(20us);
                dependency_end = steady_clock::now();
            });
            // Only the other thread can run the dependency while this function runs.
            while (!atomic_load(&is_dependency_running, memory_order::acquire))
            {
            }
            thread.continue_after({dependency}, [this](ExecutorThread& th) noexcept {
                const auto t = steady_clock::now();
                start_delays_ns.push_back(to_nanoseconds(dependency_start - queue_time));
                continue_delays_ns.push_back(to_nanoseconds(t - dependency_end));
                num_continued_by_same_thread += th.worker_index() == dependency_worker_index;
                run_round(th);
            });
        }
    }
};

// start_delay is from queue_task() to the start of the queued task, and continue_delay is from its end to the
// start of the function that waits for it.
void Executor_ContinueAfterRunningTask(benchmark::State& state)
{
    constexpr u32 num_rounds = 100;
    run_on_pinned_pool(state, {.num_threads = 2}, [&](ThreadPool& pool) {
        Executor executor{pool};
        running_task_rounds rounds{std::chrono::microseconds{state.range(0)}};
        rounds.start_delays_ns.reserve((usize)state.max_iterations * num_rounds);
        rounds.continue_delays_ns.reserve((usize)state.max_iterations * num_rounds);
        for (auto _ : state)
        {
            rounds.num_rounds_left = num_rounds;
            const auto t0 = steady_clock::now();
            executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
                rounds.run_round(thread);
            });
            state.SetIterationTime(to_seconds(steady_clock::now() - t0));
        }
        const auto num_continued = (double)rounds.continue_delays_ns.size();
        set_time_counters(state, rounds.start_delays_ns, "start_delay_");
        set_time_counters(state, rounds.continue_delays_ns, "continue_delay_");
        state.counters["same_thread_fraction"] = (double)rounds.num_continued_by_same_thread / num_continued;
    });
}
BENCHMARK(Executor_ContinueAfterRunningTask)
    ->ArgName("pause_us")
    ->Arg(0)->Arg(100)
    ->UseManualTime()
    ->Iterations(20)
    ->Unit(benchmark::kMicrosecond);

} // namespace

} // namespace floormat
