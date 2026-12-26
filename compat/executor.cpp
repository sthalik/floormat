#include "executor.hpp"
#include "event-count.hpp"
#include "thread-pool.hpp"
#include <cr/Array.h>
#include <cr/Pointer.h>

namespace floormat {

struct waiting_task_node final
{
    task* waiting_task;
    waiting_task_node* next;
};

// Marks the end of every task's list. Only its address is used.
static waiting_task_node end_of_waiting_tasks;

struct ExecutorThread::node_block final
{
    node_block* next;
    u32 num_used_nodes;
    waiting_task_node nodes[255];
};

struct Executor::state final
{
    ThreadPool& pool;
    ChaseLevBufferPool deque_buffers;
    Array<Pointer<ExecutorThread>> threads; // by worker index
    Array<task> range_tasks;                // one per range of parallel_for()
    EventCount idle_threads;
    alignas(64) volatile u32 num_unfinished_tasks = 0;
};

} // namespace floormat
