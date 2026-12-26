#include "alloc-trace-replay.hpp"
#include <algorithm>
#include <tuple>
#include <utility>
#include <cr/ArrayView.h>
#include <cr/GrowableArray.h>

namespace floormat::alloc_trace {

namespace {

bool is_allocation(replay_op op)
{
    return op == replay_op::new_object || op == replay_op::malloc_bytes || op == replay_op::calloc_bytes;
}

struct replay_thread_assignment
{
    static constexpr u32 none = (u32)-1;

    replay_thread_assignment(const replay_trace& t, u32 num_threads);

    void assign(u32 recorded_thread, u32 replay_thread);
    bool has_room_for(u32 replay_thread, u32 recorded_thread) const;

    const u32 num_recorded_threads, num_threads;
    Array<u32> assigned_replay_threads{DirectInit, num_recorded_threads, none};
    Array<u32> num_events{ValueInit, num_recorded_threads}, num_events_in_replay_thread{ValueInit, num_threads};
    // Element a*num_recorded_threads + b counts buffers that a allocated and b freed, or b allocated and a freed.
    Array<u32> num_frees_between{ValueInit, (usize)num_recorded_threads * num_recorded_threads};
    // Element a*num_threads + k is their sum over the recorded threads b assigned to replay thread k.
    Array<u32> num_frees_with_replay_thread{ValueInit, (usize)num_recorded_threads * num_threads};
    u32 max_events_in_replay_thread;
};

replay_thread_assignment::replay_thread_assignment(const replay_trace& t, u32 num_threads):
    num_recorded_threads{t.num_recorded_threads}, num_threads{num_threads}
{
    Array<u32> allocating_threads{ValueInit, t.num_slots};
    for (const replay_event& e : t.events)
    {
        const u32 r = e.recorded_thread;
        num_events[r]++;
        if (!is_allocation(e.op))
        {
            const u32 a = allocating_threads[e.op == replay_op::realloc_bytes ? e.old_slot : e.slot];
            if (a != r)
            {
                num_frees_between[(usize)a * num_recorded_threads + r]++;
                num_frees_between[(usize)r * num_recorded_threads + a]++;
            }
        }
        if (is_allocation(e.op) || e.op == replay_op::realloc_bytes)
            allocating_threads[e.slot] = r;
    }
    max_events_in_replay_thread = std::max((u32)(t.events.size() * 3 / 2 / num_threads),
                                           *std::max_element(num_events.begin(), num_events.end()));
}

void replay_thread_assignment::assign(u32 recorded_thread, u32 replay_thread)
{
    const u32 old_replay_thread = std::exchange(assigned_replay_threads[recorded_thread], replay_thread);
    for (u32 b = 0; b < num_recorded_threads; b++)
    {
        const u32 num_frees = num_frees_between[(usize)recorded_thread * num_recorded_threads + b];
        num_frees_with_replay_thread[(usize)b * num_threads + replay_thread] += num_frees;
        if (old_replay_thread != none)
            num_frees_with_replay_thread[(usize)b * num_threads + old_replay_thread] -= num_frees;
    }
    num_events_in_replay_thread[replay_thread] += num_events[recorded_thread];
    if (old_replay_thread != none)
        num_events_in_replay_thread[old_replay_thread] -= num_events[recorded_thread];
}

bool replay_thread_assignment::has_room_for(u32 replay_thread, u32 recorded_thread) const
{
    return num_events_in_replay_thread[replay_thread] + num_events[recorded_thread] <= max_events_in_replay_thread;
}

// Returns each recorded thread's replay thread. Recorded threads that free each other's buffers get different ones
// unless that gives a replay thread over 1.5 times its equal share of the events.
Array<u32> choose_replay_threads(const replay_trace& t, u32 num_threads)
{
    replay_thread_assignment a{t, num_threads};
    Array<u32> order{NoInit, a.num_recorded_threads};
    for (u32 r = 0; r < a.num_recorded_threads; r++)
        order[r] = r;
    std::stable_sort(order.begin(), order.end(), [&](u32 x, u32 y) { return a.num_events[x] > a.num_events[y]; });
    for (const u32 r : order)
    {
        const auto cost = [&](u32 k) {
            return std::tuple{!a.has_room_for(k, r), a.num_frees_with_replay_thread[(usize)r * num_threads + k],
                              a.num_events_in_replay_thread[k]};
        };
        u32 best = 0;
        for (u32 k = 1; k < num_threads; k++)
            if (cost(k) < cost(best))
                best = k;
        a.assign(r, best);
    }
    // This ends, because each new assignment lowers the number of frees between threads assigned together.
    for (bool is_changed = true; is_changed; )
    {
        is_changed = false;
        for (u32 r = 0; r < a.num_recorded_threads; r++)
        {
            const u32* const num_frees = &a.num_frees_with_replay_thread[(usize)r * num_threads];
            u32 best = a.assigned_replay_threads[r];
            for (u32 k = 0; k < num_threads; k++)
                if (num_frees[k] < num_frees[best] && a.has_room_for(k, r))
                    best = k;
            if (best != a.assigned_replay_threads[r])
            {
                a.assign(r, best);
                is_changed = true;
            }
        }
    }
    return std::move(a.assigned_replay_threads);
}

struct empty_slots
{
    empty_slots();

    void start_epoch();
    u32 take_slot(u32& num_slots);

    Array<u32> usable, emptied_in_previous_epoch, emptied_in_this_epoch;
};

empty_slots::empty_slots()
{
    for (Array<u32>* a : {&usable, &emptied_in_previous_epoch, &emptied_in_this_epoch})
        arrayReserve(*a, num_events_per_epoch);
}

void empty_slots::start_epoch()
{
    arrayAppend(usable, arrayView(emptied_in_previous_epoch));
    std::swap(emptied_in_previous_epoch, emptied_in_this_epoch);
    arrayClear(emptied_in_this_epoch);
}

u32 empty_slots::take_slot(u32& num_slots)
{
    if (usable.isEmpty())
    {
        // A 64-byte cache line holds 8 slots. Two threads never fill slots of the same line.
        constexpr u32 num_new_slots = 8;
        num_slots += num_new_slots;
        for (u32 i = 1; i <= num_new_slots; i++)
            arrayAppend(usable, num_slots - i);
    }
    const u32 slot = usable.back();
    arrayRemoveSuffix(usable);
    return slot;
}

struct filled_slot { u32 slot, replay_thread, recorded_thread; };

} // namespace

threaded_replay_trace divide_among_threads(const replay_trace& t, u32 num_threads)
{
    const Array<u32> replay_threads = choose_replay_threads(t, num_threads);
    threaded_replay_trace ret;
    ret.threads = Array<replay_thread>{ValueInit, num_threads};
    for (replay_thread& thread : ret.threads)
    {
        arrayReserve(thread.events, t.events.size());
        arrayReserve(thread.epoch_ends, t.events.size() / num_events_per_epoch + 1);
    }
    Array<empty_slots> empty{ValueInit, num_threads};
    // Indexed by t's slots, and holds ret's.
    Array<filled_slot> filled_slots{ValueInit, t.num_slots};

    const auto finish_epoch = [&] {
        for (u32 k = 0; k < num_threads; k++)
        {
            arrayAppend(ret.threads[k].epoch_ends, (u32)ret.threads[k].events.size());
            empty[k].start_epoch();
        }
    };
    const auto fill_slot = [&](u32 slot, u32 recorded_thread) {
        const u32 k = replay_threads[recorded_thread];
        filled_slots[slot] = {empty[k].take_slot(ret.num_slots), k, recorded_thread};
        return filled_slots[slot].slot;
    };
    const auto empty_slot = [&](u32 slot, u32 recorded_thread) {
        const filled_slot& s = filled_slots[slot];
        arrayAppend(empty[s.replay_thread].emptied_in_this_epoch, s.slot);
        ret.num_frees++;
        ret.num_recorded_cross_thread_frees += s.recorded_thread != recorded_thread;
        ret.num_cross_thread_frees += s.replay_thread != replay_threads[recorded_thread];
        return s.slot;
    };

    for (usize i = 0; i < t.events.size(); i++)
    {
        if (i && i % num_events_per_epoch == 0)
            finish_epoch();
        replay_event e = t.events[i];
        if (is_allocation(e.op))
            e.slot = fill_slot(e.slot, e.recorded_thread);
        else if (e.op == replay_op::realloc_bytes)
        {
            e.old_slot = empty_slot(e.old_slot, e.recorded_thread);
            e.slot = fill_slot(e.slot, e.recorded_thread);
        }
        else
            e.slot = empty_slot(e.slot, e.recorded_thread);
        arrayAppend(ret.threads[replay_threads[e.recorded_thread]].events, e);
    }
    finish_epoch();
    return ret;
}

} // namespace floormat::alloc_trace
