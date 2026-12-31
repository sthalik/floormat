#include "app.hpp"
#include "progress-deadline.hpp"
#include "compat/array-size.hpp"
#include "compat/executor.hpp"
#include "compat/thread-pool.hpp"
#include "random/random.hpp"
#include <cr/Array.h>
#include <cr/Pointer.h>

namespace floormat {

namespace {

// No member that a task writes is atomic unless it has to be, so TSan reports a task that runs too early.

constexpr u32 max_num_threads = 8;

void test_ranges(Executor& executor, u32 num_threads, u32 count, u32 grain_size)
{
    constexpr u32 max_count = 1000;
    u32 num_calls[max_count] = {}, num_ranges_by_worker_index[max_num_threads] = {};
    executor.parallel_for(count, grain_size, [&](u32 begin, u32 end, ExecutorThread& thread) noexcept {
        fm_assert(executor.is_running());
        fm_assert(thread.worker_index() < num_threads);
        fm_assert(begin % grain_size == 0 && begin < end);
        fm_assert(end == (count - begin > grain_size ? begin + grain_size : count));
        ++num_ranges_by_worker_index[thread.worker_index()];
        for (u32 i = begin; i < end; ++i)
            ++num_calls[i];
    });
    fm_assert(!executor.is_running());
    for (u32 i = 0; i < max_count; ++i)
        fm_assert(num_calls[i] == (i < count));
    u32 num_ranges = 0;
    for (u32 n : num_ranges_by_worker_index)
        num_ranges += n;
    fm_assert(num_ranges == (count + grain_size - 1) / grain_size);
}

void test_ranges(Executor& executor, u32 num_threads)
{
    for (u32 count = 0; count <= 40; ++count)
        for (u32 grain_size : { 1u, 3u, 16u, 64u })
            test_ranges(executor, num_threads, count, grain_size);
    // More ranges than a deque's first buffer holds.
    test_ranges(executor, num_threads, 1000, 1);
}

// a depends on b, and only b's function finds out that b depends on c, and then on d.
struct dependencies_found_while_running final
{
    task a, b, c, d;
    bool is_a_done = false, is_b_done = false, is_c_done = false, is_d_done = false;

    void queue_all(ExecutorThread& thread) noexcept
    {
        thread.queue_task(b, [this](ExecutorThread& th) noexcept {
            th.queue_task(c, [this](ExecutorThread&) noexcept { is_c_done = true; });
            th.continue_after({c}, [this](ExecutorThread& th2) noexcept {
                fm_assert(is_c_done && !is_a_done);
                th2.queue_task(d, [this](ExecutorThread&) noexcept { is_d_done = true; });
                th2.continue_after({d}, [this](ExecutorThread&) noexcept {
                    fm_assert(is_d_done && !is_a_done);
                    is_b_done = true;
                });
            });
        });
        thread.queue_task(a, {b}, [this](ExecutorThread&) noexcept {
            fm_assert(is_b_done);
            is_a_done = true;
        });
    }
};

void test_dependencies_found_while_running(Executor& executor)
{
    dependencies_found_while_running x;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept { x.queue_all(thread); });
    fm_assert(x.is_a_done && x.is_b_done && x.is_c_done && x.is_d_done);
}

// Gives queue_task() and continue_after() a dependency that is idle, held back, running and finished.
struct dependency_states final
{
    task idle, running, held_back, after_running, after_all;
    bool is_running_done = false, is_held_back_done = false, is_after_running_done = false;
    bool is_after_all_done = false, is_range_done = false;

    void queue_all(ExecutorThread& thread) noexcept
    {
        thread.queue_task(running, {idle}, [this](ExecutorThread& th) noexcept {
            th.queue_task(after_running, {running}, [this](ExecutorThread&) noexcept {
                fm_assert(is_running_done);
                is_after_running_done = true;
            });
            th.continue_after({idle}, [this](ExecutorThread&) noexcept { is_running_done = true; });
        });
        thread.queue_task(held_back, {running}, [this](ExecutorThread&) noexcept {
            fm_assert(is_running_done);
            is_held_back_done = true;
        });
        thread.queue_task(after_all, {idle, running, held_back}, [this](ExecutorThread&) noexcept {
            fm_assert(is_running_done && is_held_back_done);
            is_after_all_done = true;
        });
        thread.continue_after({after_all}, [this](ExecutorThread& th) noexcept {
            fm_assert(is_after_all_done);
            // All of them have finished.
            th.continue_after({running, held_back, after_all}, [this](ExecutorThread&) noexcept {
                is_range_done = true;
            });
        });
    }
};

void test_dependency_states(Executor& executor)
{
    dependency_states x;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept { x.queue_all(thread); });
    fm_assert(x.is_after_running_done && x.is_range_done);
}

void test_queue_twice(Executor& executor)
{
    task a, b;
    u32 num_runs = 0;
    for (u32 i = 1; i <= 3; ++i)
    {
        executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
            thread.queue_task(b, [&](ExecutorThread& th) noexcept {
                // b runs until this function returns and holds back a, so neither takes a second function.
                th.queue_task(a, {b}, [&](ExecutorThread&) noexcept { ++num_runs; });
                th.queue_task(a, [&](ExecutorThread&) noexcept { fm_abort("a's second function ran"); });
                th.queue_task(b, [&](ExecutorThread&) noexcept { fm_abort("b's second function ran"); });
            });
        });
        fm_assert(num_runs == i);
    }
}

void wait_until_equal(const volatile u32& value, u32 expected) noexcept
{
    while (atomic_load(&value, memory_order::acquire) != expected)
        std::this_thread::yield();
}

// Runs one task per thread. Each waits until all of them have started, and then all queue the same task.
void test_all_threads_at_once(Executor& executor, u32 num_running_threads)
{
    task tasks[max_num_threads], shared_task;
    volatile u32 num_started_tasks = 0, num_queue_calls = 0;
    u32 num_tasks_by_worker_index[max_num_threads] = {}, num_shared_task_runs = 0;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
        for (u32 i = 0; i < num_running_threads; ++i)
            thread.queue_task(tasks[i], [&](ExecutorThread& th) noexcept {
                ++num_tasks_by_worker_index[th.worker_index()];
                atomic_fetch_add(&num_started_tasks, 1u, memory_order::acq_rel);
                wait_until_equal(num_started_tasks, num_running_threads);
                th.queue_task(shared_task, [&](ExecutorThread&) noexcept {
                    // A queue_task() call after this function returns would rightly run it again.
                    wait_until_equal(num_queue_calls, num_running_threads);
                    ++num_shared_task_runs;
                });
                atomic_fetch_add(&num_queue_calls, 1u, memory_order::acq_rel);
            });
    });
    for (u32 i = 0; i < max_num_threads; ++i)
        fm_assert(num_tasks_by_worker_index[i] <= 1);
    fm_assert(num_started_tasks == num_running_threads);
    fm_assert(num_shared_task_runs == 1);
}

// The waiting tasks all become ready when dependency returns. Each waits until all of them have started.
void test_waiting_tasks_at_once(Executor& executor, u32 num_waiting_tasks)
{
    task dependency, tasks[max_num_threads];
    volatile u32 num_started_tasks = 0;
    u32 num_tasks_by_worker_index[max_num_threads] = {}, dependency_worker_index = 0;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
        thread.queue_task(dependency, [&](ExecutorThread& th) noexcept {
            dependency_worker_index = th.worker_index();
            for (u32 i = 0; i < num_waiting_tasks; ++i)
                th.queue_task(tasks[i], {dependency}, [&](ExecutorThread& th2) noexcept {
                    ++num_tasks_by_worker_index[th2.worker_index()];
                    atomic_fetch_add(&num_started_tasks, 1u, memory_order::acq_rel);
                    wait_until_equal(num_started_tasks, num_waiting_tasks);
                });
        });
    });
    fm_assert(num_started_tasks == num_waiting_tasks);
    // One of them always stays on the thread that ran dependency.
    fm_assert(num_tasks_by_worker_index[dependency_worker_index] == 1);
}

void test_queue_running_task_from_another_thread(Executor& executor)
{
    task a;
    volatile u32 is_a_running = 0, is_a_queued_twice = 0;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
        thread.queue_task(a, [&](ExecutorThread&) noexcept {
            atomic_store(&is_a_running, 1u, memory_order::release);
            wait_until_equal(is_a_queued_twice, 1);
        });
        wait_until_equal(is_a_running, 1);
        thread.queue_task(a, [](ExecutorThread&) noexcept { fm_abort("a's second function ran"); });
        atomic_store(&is_a_queued_twice, 1u, memory_order::release);
    });
}

// The dependency of a's next function finishes while a's first function still runs.
void test_dependency_finishes_before_function_returns(Executor& executor)
{
    task a, dependency, after_dependency;
    volatile u32 is_dependency_added = 0, is_dependency_finished = 0;
    bool is_first_function_done = false, is_next_function_done = false;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
        thread.queue_task(a, [&](ExecutorThread& th) noexcept {
            th.queue_task(dependency, [&](ExecutorThread&) noexcept { wait_until_equal(is_dependency_added, 1); });
            th.queue_task(after_dependency, {dependency}, [&](ExecutorThread&) noexcept {
                atomic_store(&is_dependency_finished, 1u, memory_order::release);
            });
            th.continue_after({dependency}, [&](ExecutorThread&) noexcept {
                fm_assert(is_first_function_done);
                is_next_function_done = true;
            });
            atomic_store(&is_dependency_added, 1u, memory_order::release);
            wait_until_equal(is_dependency_finished, 1);
            is_first_function_done = true;
        });
    });
    fm_assert(is_next_function_done);
}

// With two threads, the one that ran a's first function runs blocker until a's next function has run.
void test_continue_on_another_thread(Executor& executor, u32 num_running_threads)
{
    task a, dependency, blocker;
    volatile u32 is_dependency_running = 0, is_blocker_running = 0, is_next_function_done = 0;
    struct { u32 of_first_function = 0, of_next_function = 0; } worker_index;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
        thread.queue_task(a, [&](ExecutorThread& th) noexcept {
            worker_index.of_first_function = th.worker_index();
            th.queue_task(dependency, [&](ExecutorThread&) noexcept {
                atomic_store(&is_dependency_running, 1u, memory_order::release);
                wait_until_equal(is_blocker_running, 1);
            });
            wait_until_equal(is_dependency_running, 1);
            th.queue_task(blocker, [&](ExecutorThread&) noexcept {
                atomic_store(&is_blocker_running, 1u, memory_order::release);
                wait_until_equal(is_next_function_done, 1);
            });
            th.continue_after({dependency}, [&](ExecutorThread& th2) noexcept {
                worker_index.of_next_function = th2.worker_index();
                atomic_store(&is_next_function_done, 1u, memory_order::release);
            });
        });
    });
    fm_assert(is_next_function_done);
    if (num_running_threads == 2)
        fm_assert(worker_index.of_first_function != worker_index.of_next_function);
}

void test_destroy_finished_task(Executor& executor)
{
    Pointer<task> a{InPlaceInit};
    task b;
    executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
        thread.queue_task(*a, [](ExecutorThread&) noexcept {});
        thread.queue_task(b, {*a}, [&](ExecutorThread&) noexcept { a = nullptr; });
    });
    fm_assert(!a);
}

// A job submitted to the pool keeps one worker busy while the executor runs tasks on the others.
void test_submitted_job(ThreadPool& pool, Executor& executor)
{
    volatile u32 is_job_running = 0, are_tasks_done = 0, is_job_done = 0;
    pool.submit([&](u32) noexcept {
        atomic_store(&is_job_running, 1u, memory_order::release);
        wait_until_equal(are_tasks_done, 1);
        atomic_store(&is_job_done, 1u, memory_order::release);
    });
    wait_until_equal(is_job_running, 1);
    test_dependencies_found_while_running(executor);
    atomic_store(&are_tasks_done, 1u, memory_order::release);
    wait_until_equal(is_job_done, 1);
}

// More dependencies and more waiting tasks than one block of list nodes holds.
void test_many_dependencies(Executor& executor)
{
    constexpr u32 num_tasks = 1000;
    task first, last;
    Array<task> tasks{ValueInit, num_tasks};
    Array<task*> pointers{ValueInit, num_tasks};
    Array<u32> values{ValueInit, num_tasks};
    for (u32 i = 0; i < num_tasks; ++i)
        pointers[i] = &tasks[i];

    for (u32 round = 1; round <= 3; ++round)
    {
        u32 first_value = 0, sum = 0, sum_after_range = 0;
        executor.parallel_for(1, 1, [&](u32, u32, ExecutorThread& thread) noexcept {
            thread.queue_task(first, [&](ExecutorThread&) noexcept { first_value = round; });
            for (u32 i = 0; i < num_tasks; ++i)
                thread.queue_task(tasks[i], {first}, [&, i](ExecutorThread&) noexcept {
                    values[i] = first_value;
                });
            thread.queue_task(last, ArrayView<task* const>{pointers}, [&](ExecutorThread&) noexcept {
                for (u32 value : values)
                    sum += value;
            });
            thread.continue_after(ArrayView<task* const>{pointers}, [&](ExecutorThread&) noexcept {
                for (u32 value : values)
                    sum_after_range += value;
            });
        });
        fm_assert(sum == num_tasks * round);
        fm_assert(sum_after_range == num_tasks * round);
    }
}

constexpr u32 max_num_nodes = 96, max_num_dependencies = 6, max_num_requests = 32;

struct graph_node final
{
    task t;
    u32 dependencies[max_num_dependencies];
    u32 num_dependencies;
    volatile u8 is_done;
    u32 num_runs, value, expected_value;
};

// Each node is made on request, once, after the nodes that it depends on.
struct random_graph final
{
    graph_node nodes[max_num_nodes];
    u32 requested_nodes[max_num_requests];
    u32 num_nodes, num_requests;

    void randomize(Random::xoshiro256starstar& rng) noexcept
    {
        auto next_below = [&rng](u32 n) { return (u32)(Random::next(rng) % n); };
        num_nodes = 1 + next_below(max_num_nodes);
        for (u32 i = 0; i < num_nodes; ++i)
        {
            auto& node = nodes[i];
            node.num_dependencies = i ? next_below(max_num_dependencies + 1) : 0;
            node.is_done = 0;
            node.num_runs = 0;
            node.value = 0;
            node.expected_value = i + 1;
            for (u32 k = 0; k < node.num_dependencies; ++k)
            {
                // A dependency always has a lower index, so there is no circle. One may repeat.
                const u32 dependency = next_below(i);
                node.dependencies[k] = dependency;
                node.expected_value += nodes[dependency].expected_value;
            }
        }
        num_requests = 1 + next_below(max_num_requests);
        for (u32 i = 0; i < num_requests; ++i)
            requested_nodes[i] = next_below(num_nodes);
    }

    void make_value(u32 i) noexcept
    {
        auto& node = nodes[i];
        // Another request may have queued the task again after it finished.
        if (!atomic_load(&node.is_done, memory_order::acquire))
        {
            u32 value = i + 1;
            for (u32 k = 0; k < node.num_dependencies; ++k)
            {
                const auto& dependency = nodes[node.dependencies[k]];
                fm_assert(atomic_load(&dependency.is_done, memory_order::relaxed));
                value += dependency.value;
            }
            node.value = value;
            ++node.num_runs;
            atomic_store(&node.is_done, u8{1}, memory_order::release);
        }
    }

    // Node i's task finds its dependencies when it runs.
    task& request(ExecutorThread& thread, u32 i) noexcept
    {
        auto& node = nodes[i];
        if (!atomic_load(&node.is_done, memory_order::acquire))
            thread.queue_task(node.t, [this, i](ExecutorThread& th) noexcept {
                auto& n = nodes[i];
                if (!atomic_load(&n.is_done, memory_order::acquire))
                {
                    task* dependencies[max_num_dependencies];
                    for (u32 k = 0; k < n.num_dependencies; ++k)
                        dependencies[k] = &request(th, n.dependencies[k]);
                    th.continue_after(ArrayView<task* const>{dependencies, n.num_dependencies},
                                      [this, i](ExecutorThread&) noexcept { make_value(i); });
                }
            });
        return node.t;
    }

    // Node i's task gets its dependencies when it's queued.
    task& request_with_dependencies(ExecutorThread& thread, u32 i) noexcept
    {
        auto& node = nodes[i];
        if (!atomic_load(&node.is_done, memory_order::acquire))
        {
            task* dependencies[max_num_dependencies];
            for (u32 k = 0; k < node.num_dependencies; ++k)
                dependencies[k] = &request(thread, node.dependencies[k]);
            thread.queue_task(node.t, ArrayView<task* const>{dependencies, node.num_dependencies},
                              [this, i](ExecutorThread&) noexcept { make_value(i); });
        }
        return node.t;
    }

    void check_node(u32 i) const noexcept
    {
        const auto& node = nodes[i];
        fm_assert(atomic_load(&node.is_done, memory_order::relaxed));
        fm_assert(node.num_runs == 1);
        fm_assert(node.value == node.expected_value);
    }

    void run(Executor& executor) noexcept
    {
        executor.parallel_for(num_requests, 1, [this](u32 r, u32, ExecutorThread& thread) noexcept {
            const u32 i = requested_nodes[r];
            task& t = r % 2 ? request_with_dependencies(thread, i) : request(thread, i);
            if (r % 4 < 2)
                thread.continue_after({t}, [this, i](ExecutorThread&) noexcept { check_node(i); });
        });
        for (u32 r = 0; r < num_requests; ++r)
            check_node(requested_nodes[r]);
        for (u32 i = 0; i < num_nodes; ++i)
            if (nodes[i].is_done)
                check_node(i);
            else
                fm_assert(nodes[i].num_runs == 0);
    }
};

void test_executor_with_pool(thread_pool_options options, u32 idle_spin_usec, u32 num_graphs)
{
    const u32 num_threads = options.num_threads;
    const u32 num_running_threads = options.is_caller_running_jobs ? num_threads : num_threads - 1;
    run_with_progress_deadline("executor", [&](volatile u32& progress) {
        ThreadPool pool{move(options)};
        Executor executor{pool, idle_spin_usec}, second_executor{pool, idle_spin_usec};
        test_ranges(executor, num_threads);
        atomic_fetch_add(&progress, 1u, memory_order::relaxed);
        for (u32 i = 0; i < 200; ++i)
        {
            test_dependencies_found_while_running(executor);
            test_dependency_states(executor);
            test_queue_twice(executor);
            test_destroy_finished_task(executor);
            test_dependencies_found_while_running(second_executor);
            test_all_threads_at_once(executor, num_running_threads);
            for (u32 n = 1; n <= num_running_threads; ++n)
                test_waiting_tasks_at_once(executor, n);
            if (num_running_threads >= 2)
            {
                test_queue_running_task_from_another_thread(executor);
                test_dependency_finishes_before_function_returns(executor);
                test_continue_on_another_thread(executor, num_running_threads);
                test_submitted_job(pool, executor);
            }
            atomic_fetch_add(&progress, 1u, memory_order::relaxed);
        }
        for (u32 i = 0; i < 5; ++i)
        {
            test_many_dependencies(executor);
            atomic_fetch_add(&progress, 1u, memory_order::relaxed);
        }

        Random::xoshiro256starstar rng;
        Random::seed(rng, num_threads);
        random_graph graph{};
        for (u32 i = 0; i < num_graphs; ++i)
        {
            graph.randomize(rng);
            graph.run(executor);
            atomic_fetch_add(&progress, 1u, memory_order::relaxed);
        }
    });
}

} // namespace

void Test::test_executor()
{
    for (u32 idle_spin_usec : { 0u, 20u, 1000u })
    {
        for (u32 num_threads : { 1u, 2u, 4u, 8u })
            test_executor_with_pool({.num_threads = num_threads}, idle_spin_usec, 4000);
        test_executor_with_pool({.num_threads = 4, .is_caller_running_jobs = false}, idle_spin_usec, 4000);
    }
}

} // namespace floormat
