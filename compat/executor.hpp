#pragma once
#include "chase-lev-deque.hpp"
#include "defs.hpp"
#include "integer-types.hpp"
#include "task.hpp"
#include <initializer_list>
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
    u32 _worker_index;

public:
    explicit ExecutorThread(Executor& executor, ChaseLevBufferPool& pool, u32 worker_index) noexcept;
    ~ExecutorThread() noexcept;
    fm_DISABLE_MOVE_COPY(ExecutorThread);

    u32 worker_index() const noexcept;

    // Runs function once all dependencies have finished. Does nothing when t is already queued or running.
    void queue_task(task& t, task_function function) noexcept;
    void queue_task(task& t, std::initializer_list<Reference<task>> dependencies, task_function function) noexcept;
    void queue_task(task& t, ArrayView<task* const> dependencies, task_function function) noexcept;

    // Returns at once. The running task goes on with function, maybe on another thread, once all dependencies
    // have finished. Each function may call it once, and must not capture its local variables by reference.
    void continue_after(std::initializer_list<Reference<task>> dependencies, task_function function) noexcept;
    void continue_after(ArrayView<task* const> dependencies, task_function function) noexcept;
};

class Executor final
{
    struct state;
    state* _state;

    void parallel_for_impl(u32 count, u32 grain_size,
                           void (*run)(void* body, u32 begin, u32 end, ExecutorThread& thread) noexcept,
                           void* body) noexcept;

public:
    // The pool must outlive the executor.
    explicit Executor(ThreadPool& pool) noexcept;
    ~Executor() noexcept;
    fm_DISABLE_MOVE_COPY(Executor);

    // Any thread may call it.
    bool is_running() const noexcept;
    // Calls body(begin, end, thread) in one task per grain_size range of [0, count). Returns when these and all
    // tasks that they queued have finished. Only the pool's constructing thread may call it, never from a task.
    template<typename F> void parallel_for(u32 count, u32 grain_size, F&& body) noexcept;
};

} // namespace floormat
