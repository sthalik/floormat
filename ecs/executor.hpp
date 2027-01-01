#pragma once
#include "compat/chase-lev-deque.hpp"
#include "compat/defs.hpp"
#include "compat/integer-types.hpp"
#include "task.hpp"
#include <initializer_list>
#include <type_traits>
#include <cr/ArrayView.h>
#include <cr/Reference.h>

namespace floormat {

class Executor;
class ThreadPool;

// One thread of the executor. A task gets the one that it runs on, and may use it only until its function returns.
class ExecutorThread final
{
    friend class Executor;
    struct node_block;

    Executor& _executor;
    ChaseLevDeque<task> _deque;
    task* _running_task = nullptr;
    node_block* _first_node_block = nullptr;
    node_block* _current_node_block = nullptr;
    u64 _thread_id = 0;
    u32 _worker_index;

    waiting_task_node& allocate_node() noexcept;
    bool try_claim_task(task& t, task_function& function) noexcept;
    void set_next_function(task_function& function) noexcept;
    void add_dependency(task& t, task& dependency) noexcept;
    // Returns the number of t's unfinished dependencies that are left. At 0, the caller has to run t or push it.
    static u32 finish_dependency(task& t) noexcept;
    void push_task(task& t) noexcept;
    task* take_or_steal_task() noexcept;
    // Returns a task that the caller has to run next, or null.
    task* run_task(task& t) noexcept;
    void run_tasks() noexcept;

public:
    explicit ExecutorThread(Executor& executor, ChaseLevBufferPool& pool, u32 worker_index) noexcept;
    ~ExecutorThread() noexcept;
    fm_DISABLE_MOVE_COPY(ExecutorThread);

    u32 worker_index() const noexcept;

    // Queues t to run function. Like the overloads below, does nothing when t is already queued or running.
    void queue_task(task& t, task_function function) noexcept;
    // Runs function once all dependencies have finished. One that isn't queued or running counts as finished.
    // Tasks that depend on each other in a circle never run, and then parallel_for() never returns.
    void queue_task(task& t, std::initializer_list<Reference<task>> dependencies, task_function function) noexcept;
    void queue_task(task& t, ArrayView<task* const> dependencies, task_function function) noexcept;

    // Returns at once. The running task goes on with function, maybe on another thread, once all dependencies
    // have finished. One that isn't queued or running counts as finished. Each function may call it once.
    void continue_after(std::initializer_list<Reference<task>> dependencies, task_function function) noexcept;
    void continue_after(ArrayView<task* const> dependencies, task_function function) noexcept;
};

// A task may depend only on tasks that the same executor runs.
class Executor final
{
    friend class ExecutorThread;
    struct state;
    state* _state;

    void parallel_for_impl(u32 count, u32 grain_size,
                           void (*run)(void* body, u32 begin, u32 end, ExecutorThread& thread) noexcept,
                           void* body) noexcept;

public:
    // The pool must outlive the executor. An idle thread spins for idle_spin_usec before it sleeps, because a
    // sleeping CPU may take over 50 us to wake up. Zero means it sleeps at once.
    explicit Executor(ThreadPool& pool, u32 idle_spin_usec = 1000) noexcept;
    ~Executor() noexcept;
    fm_DISABLE_MOVE_COPY(Executor);

    // Any thread may call it.
    bool is_running() const noexcept;
    // Calls body(begin, end, thread) in one task per grain_size range of [0, count). Returns when these and all
    // tasks that they queued have finished. Only the pool's constructing thread may call it, never from a task.
    template<typename F> void parallel_for(u32 count, u32 grain_size, F&& body) noexcept;
};

template<typename F> void Executor::parallel_for(u32 count, u32 grain_size, F&& body) noexcept
{
    using B = std::remove_reference_t<F>;
    parallel_for_impl(count, grain_size, [](void* p, u32 begin, u32 end, ExecutorThread& thread) noexcept {
        (*static_cast<B*>(p))(begin, end, thread);
    }, const_cast<void*>(static_cast<const void*>(__builtin_addressof(body))));
}

} // namespace floormat
