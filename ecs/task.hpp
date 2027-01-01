#pragma once
#include "compat/defs.hpp"
#include "compat/inplace-function.hpp"
#include "compat/integer-types.hpp"

namespace floormat {

class ExecutorThread;
struct waiting_task_node;

// Runs on any thread of the executor. Its captures must fit in 48 bytes and are destroyed when it returns, so a
// function that it queues or continues with must not refer to them or to its local variables.
using task_function = inplace_function<void(ExecutorThread& thread) noexcept, 48>;

class task final
{
    friend class Executor;
    friend class ExecutorThread;

    task_function _function;
    // Null unless the task is queued or running. The list ends in &end_of_waiting_tasks.
    waiting_task_node* volatile _first_waiting_task = nullptr;
    // Counts the running function as one, so that what it gives to continue_after() starts only after it returns.
    volatile u32 _num_unfinished_dependencies = 0;

public:
    task() noexcept = default;
    // The task must not be queued or running.
    ~task() noexcept;
    fm_DISABLE_MOVE_COPY(task);
};

} // namespace floormat
