#include "executor.hpp"
#include "compat/array-size.hpp"
#include "compat/assert.hpp"
#include "compat/atomic.hpp"
#include "compat/chase-lev-deque.inl"
#include "compat/event-count.hpp"
#include "compat/nanosecond.inl"
#include "compat/thread-id.hpp"
#include "compat/thread-pool.hpp"
#include "compat/timer.hpp"
#include "compat/stl/thread.hpp"
#include <cr/GrowableArray.h>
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
    Ns idle_spin_duration;
    EventCount idle_threads;
    alignas(64) volatile u32 num_unfinished_tasks = 0;
};

task::~task() noexcept
{
    fm_assert(!atomic_load(&_first_waiting_task, memory_order::acquire));
}

ExecutorThread::ExecutorThread(Executor& executor, ChaseLevBufferPool& pool, u32 worker_index) noexcept:
    _executor{executor}, _deque{pool}, _worker_index{worker_index}
{
}

ExecutorThread::~ExecutorThread() noexcept
{
    while (node_block* b = _first_node_block)
    {
        _first_node_block = b->next;
        delete b;
    }
}

u32 ExecutorThread::worker_index() const noexcept
{
    return _worker_index;
}

waiting_task_node& ExecutorThread::allocate_node() noexcept
{
    node_block* b = _current_node_block;
    if (!b || b->num_used_nodes == array_size(b->nodes))
    {
        node_block*& next = b ? b->next : _first_node_block;
        if (!next)
        {
            next = new node_block;
            next->next = nullptr;
        }
        next->num_used_nodes = 0;
        b = next;
        _current_node_block = b;
    }
    return b->nodes[b->num_used_nodes++];
}

bool ExecutorThread::try_claim_task(task& t, task_function& function) noexcept
{
    fm_assert(function);
    fm_debug3_assert(curthread_id() == _thread_id);
    waiting_task_node* first = nullptr;
    // Acquire, because the thread that ran t last wrote its other members.
    if (!atomic_compare_exchange(&t._first_waiting_task, first, &end_of_waiting_tasks, memory_order::acquire))
        return false;
    else
    {
        t._function = move(function);
        // Keeps t from starting before all its dependencies are added.
        atomic_store(&t._num_unfinished_dependencies, 1u, memory_order::relaxed);
        atomic_fetch_add(&_executor._state->num_unfinished_tasks, 1u, memory_order::relaxed);
        return true;
    }
}

void ExecutorThread::set_next_function(task_function& function) noexcept
{
    fm_assert(function);
    fm_debug3_assert(curthread_id() == _thread_id);
    fm_assert(_running_task && !_running_task->_function);
    _running_task->_function = move(function);
}

void ExecutorThread::add_dependency(task& t, task& dependency) noexcept
{
    fm_debug3_assert(&t != &dependency);
    waiting_task_node* first = atomic_load(&dependency._first_waiting_task, memory_order::acquire);
    if (first)
    {
        waiting_task_node& node = allocate_node();
        node.waiting_task = &t;
        // Raised first, because dependency may finish as soon as the node is on its list.
        atomic_fetch_add(&t._num_unfinished_dependencies, 1u, memory_order::relaxed);
        do
            node.next = first;
        while (!atomic_compare_exchange(&dependency._first_waiting_task, first, &node, memory_order::acq_rel)
               && first);
        // Null means that dependency finished before the node was on its list.
        if (!first)
        {
            atomic_fetch_sub(&t._num_unfinished_dependencies, 1u, memory_order::relaxed);
            --_current_node_block->num_used_nodes;
        }
    }
}

u32 ExecutorThread::finish_dependency(task& t) noexcept
{
    u32 old = atomic_fetch_sub(&t._num_unfinished_dependencies, 1u, memory_order::acq_rel);
    fm_assert(old != 0);
    return old - 1;
}

void ExecutorThread::push_task(task& t) noexcept
{
    _deque.push(&t);
    _executor._state->idle_threads.notify_one();
}

void ExecutorThread::queue_task(task& t, task_function function) noexcept
{
    if (try_claim_task(t, function) && finish_dependency(t) == 0)
        push_task(t);
}

void ExecutorThread::queue_task(task& t, std::initializer_list<Reference<task>> dependencies,
                                task_function function) noexcept
{
    if (try_claim_task(t, function))
    {
        for (task& dependency : dependencies)
            add_dependency(t, dependency);
        if (finish_dependency(t) == 0)
            push_task(t);
    }
}

void ExecutorThread::queue_task(task& t, ArrayView<task* const> dependencies, task_function function) noexcept
{
    if (try_claim_task(t, function))
    {
        for (task* dependency : dependencies)
            add_dependency(t, *dependency);
        if (finish_dependency(t) == 0)
            push_task(t);
    }
}

void ExecutorThread::continue_after(std::initializer_list<Reference<task>> dependencies,
                                    task_function function) noexcept
{
    set_next_function(function);
    for (task& dependency : dependencies)
        add_dependency(*_running_task, dependency);
}

void ExecutorThread::continue_after(ArrayView<task* const> dependencies, task_function function) noexcept
{
    set_next_function(function);
    for (task* dependency : dependencies)
        add_dependency(*_running_task, *dependency);
}

task* ExecutorThread::take_or_steal_task() noexcept
{
    if (task* taken = _deque.take())
        return taken;
    else
    {
        auto& threads = _executor._state->threads;
        const u32 num_threads = (u32)threads.size();
        for (u32 i = 1; i < num_threads; ++i)
            if (task* stolen = threads[(_worker_index + i) % num_threads]->_deque.steal())
                return stolen;
        return nullptr;
    }
}

task* ExecutorThread::run_task(task& t) noexcept
{
    for (;;)
    {
        atomic_store(&t._num_unfinished_dependencies, 1u, memory_order::relaxed);
        {
            // Destroys the captures before t finishes and before another thread can run its next function.
            task_function function = move(t._function);
            _running_task = &t;
            function(*this);
            _running_task = nullptr;
        }
        if (!t._function)
            break;
        // Unless this was the last one, whoever finishes the last dependency runs or pushes t.
        if (finish_dependency(t) != 0)
            return nullptr;
    }

    // After the exchange, t may be queued again or destroyed.
    waiting_task_node* node = atomic_exchange(&t._first_waiting_task, nullptr, memory_order::acq_rel);
    // This thread runs one of the tasks itself, since waking another thread takes longer.
    task* next_task = nullptr;
    for (; node != &end_of_waiting_tasks; node = node->next)
        if (finish_dependency(*node->waiting_task) == 0)
        {
            if (next_task)
                push_task(*next_task);
            next_task = node->waiting_task;
        }

    auto& s = *_executor._state;
    u32 old = atomic_fetch_sub(&s.num_unfinished_tasks, 1u, memory_order::acq_rel);
    fm_assert(old != 0);
    if (old == 1)
        s.idle_threads.notify_all();
    return next_task;
}

void ExecutorThread::run_tasks() noexcept
{
    _thread_id = curthread_id();
    auto& s = *_executor._state;
    auto has_task_in_deque = [&s] {
        for (const auto& thread : s.threads)
            if (!thread->_deque.empty())
                return true;
        return false;
    };
    auto try_find_task_while_spinning = [&s, &has_task_in_deque] {
        const Time spin_start = Time::now();
        while (Time::now() - spin_start < s.idle_spin_duration
               && atomic_load(&s.num_unfinished_tasks, memory_order::relaxed) != 0)
        {
            cpu_relax();
            if (has_task_in_deque())
                return true;
            // Frees the CPU for a thread that has work, when there are more threads than CPUs.
            std::this_thread::yield();
        }
        return false;
    };

    for (;;)
        if (task* t = take_or_steal_task())
            do
                t = run_task(*t);
            while (t);
        else if (s.idle_spin_duration == Ns{} || !try_find_task_while_spinning())
        {
            u32 key = s.idle_threads.prepare_wait();
            // Acquire makes the tasks' writes visible to the caller of parallel_for().
            if (atomic_load(&s.num_unfinished_tasks, memory_order::acquire) == 0)
            {
                s.idle_threads.cancel_wait();
                break;
            }
            else if (has_task_in_deque())
                s.idle_threads.cancel_wait();
            else
                s.idle_threads.commit_wait(key);
        }
}

Executor::Executor(ThreadPool& pool, u32 idle_spin_usec) noexcept:
    _state{new state{pool, {}, {}, {}, idle_spin_usec * Microsecond, {}}}
{
    auto& s = *_state;
    const u32 num_threads = pool.num_threads();
    arrayReserve(s.threads, num_threads);
    for (u32 i = 0; i < num_threads; ++i)
        arrayAppend(s.threads, InPlaceInit, InPlaceInit, *this, s.deque_buffers, i);
}

Executor::~Executor() noexcept
{
    fm_assert(!is_running());
    delete _state;
}

bool Executor::is_running() const noexcept
{
    return atomic_load(&_state->num_unfinished_tasks, memory_order::relaxed) != 0;
}

void Executor::parallel_for_impl(u32 count, u32 grain_size,
                                 void (*run)(void* body, u32 begin, u32 end, ExecutorThread& thread) noexcept,
                                 void* body) noexcept
{
    auto& s = *_state;
    fm_assert(!is_running());
    fm_assert(grain_size >= 1);
    if (count == 0)
        return;

    const u32 num_ranges = count / grain_size + (count % grain_size != 0);
    if (s.range_tasks.size() < num_ranges)
        s.range_tasks = Array<task>{ValueInit, (usize)num_ranges + num_ranges / 2};
    for (auto& thread : s.threads)
        thread->_current_node_block = nullptr;

    // The calling thread owns this deque, since the pool gives it worker index 0.
    auto& caller = *s.threads[0];
    caller._thread_id = curthread_id();
    for (u32 i = 0; i < num_ranges; ++i)
    {
        const u32 begin = i * grain_size;
        const u32 end = count - begin > grain_size ? begin + grain_size : count;
        caller.queue_task(s.range_tasks[i], [run, body, begin, end](ExecutorThread& thread) noexcept {
            run(body, begin, end, thread);
        });
    }

    s.pool.parallel_for((u32)s.threads.size(), 1, [&s](u32, u32, u32 worker_index) noexcept {
        s.threads[worker_index]->run_tasks();
    });
    fm_assert(!is_running());
}

} // namespace floormat
