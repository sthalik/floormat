#include "app.hpp"
#include "bench/alloc-trace-replay.hpp"
#include "compat/assert.hpp"
#include <random>
#include <cr/GrowableArray.h>

namespace floormat {

using namespace floormat::alloc_trace;

namespace {

void check_slots_freed_once(const replay_trace& t)
{
    Array<bool> is_live{ValueInit, t.num_slots};
    for (const replay_event& e : t.events)
        switch (e.op)
        {
        case replay_op::new_object:
        case replay_op::malloc_bytes:
        case replay_op::calloc_bytes:
            fm_assert(!is_live[e.slot]);
            is_live[e.slot] = true;
            break;
        case replay_op::realloc_bytes:
            fm_assert(is_live[e.old_slot] && !is_live[e.slot]);
            is_live[e.old_slot] = false;
            is_live[e.slot] = true;
            break;
        case replay_op::delete_object:
        case replay_op::free_bytes:
            fm_assert(is_live[e.slot]);
            is_live[e.slot] = false;
            break;
        }
    for (bool x : is_live)
        fm_assert(!x);
}

void test_address_allocated_again_before_its_free()
{
    // Another thread freed 0x7f0000010000 between its two allocations.
    constexpr trace_record records[] = {
        {0x7f0000010000, 0, 37, 0, kind_malloc},
        {0x7f0000020000, 0, 53, 0, kind_new},
        {0x7f0000010000, 0, 71, 0, kind_malloc},
        {0x7f0000010000, 0, 0, 0, kind_free},
        {0x7f0000020000, 0, 0, 0, kind_delete},
    };
    const replay_trace t = convert_trace(records);
    fm_assert(t.is_replayable && t.num_allocations == 3 && t.num_unmatched_frees == 0 && t.num_freed_at_end == 0);
    fm_assert(t.max_live_bytes == 53 + 71);
    check_slots_freed_once(t);
}

void test_realloc_to_address_still_live()
{
    constexpr trace_record records[] = {
        {0x7f0000030000, 0, 37, 0, kind_malloc},
        {0x7f0000040000, 0, 53, 0, kind_malloc},
        {0x7f0000040000, 0x7f0000030000, 97, 0, kind_realloc},
        {0x7f0000040000, 0, 0, 0, kind_free},
    };
    const replay_trace t = convert_trace(records);
    fm_assert(t.is_replayable && t.num_allocations == 2 && t.num_reallocations == 1);
    fm_assert(t.num_unmatched_frees == 0 && t.num_freed_at_end == 0 && t.max_live_bytes == 97);
    check_slots_freed_once(t);
}

void test_records_the_replayers_dont_support()
{
    constexpr trace_record unsupported[] = {
        {0x7f0000050000, 0, 101, 65536, kind_malloc},
        {0x7f0000050000, 0, 101, 24, kind_malloc},
        {0x7f0000050000, 0, u64{5} << 30, 0, kind_malloc},
        {0x7f0000050000, 0, 101, 0, kind_free + 1},
    };
    for (const trace_record& r : unsupported)
    {
        const trace_record records[] = {r, {r.ptr, 0, 0, 0, kind_free}};
        fm_assert(!convert_trace(records).is_replayable);
    }

    constexpr trace_record supported[] = {
        {0x7f0000060000, 0, 101, 8192, kind_malloc},
        {0x7f0000070000, 0, 103, 8, kind_new},
        {0x7f0000060000, 0, 0, 0, kind_free},
        {0x7f0000070000, 0, 0, 0, kind_delete},
    };
    const replay_trace t = convert_trace(supported);
    fm_assert(t.is_replayable && t.num_allocations == 2);
    fm_assert(t.events[0].align_log2 == 13 && t.events[1].align_log2 == 4);
    check_slots_freed_once(t);
}

Array<trace_record> make_random_trace(std::minstd_rand& rng, u32 num_records, u16 num_threads)
{
    struct live_buffer { u64 ptr; u16 thread; };

    const auto random = [&](u32 n) { return (u32)(rng() % n); };
    Array<trace_record> records;
    arrayReserve(records, num_records);
    Array<live_buffer> live;
    arrayReserve(live, num_records);
    Array<u64> free_ptrs;
    arrayReserve(free_ptrs, num_records);
    u64 max_ptr = 0x7f0000080000;
    const auto take_ptr = [&] {
        if (free_ptrs.isEmpty())
            return max_ptr += 16;
        else
        {
            const u64 ptr = free_ptrs.back();
            arrayRemoveSuffix(free_ptrs);
            return ptr;
        }
    };
    for (u32 i = 0; i < num_records; i++)
    {
        const u32 op = random(20);
        const u16 thread = (u16)random(num_threads);
        const u64 bytes = 1 + random(500);
        if (live.isEmpty() || op < 10)
        {
            const u64 ptr = take_ptr();
            arrayAppend(records, trace_record{ptr, 0, bytes, 0, kind_malloc, thread});
            arrayAppend(live, live_buffer{ptr, thread});
        }
        else
        {
            const u32 j = random((u32)live.size());
            const live_buffer b = live[j];
            if (op < 12)
            {
                const u64 ptr = take_ptr();
                arrayAppend(records, trace_record{ptr, b.ptr, bytes, 0, kind_realloc, thread});
                live[j] = {ptr, thread};
            }
            else
            {
                arrayAppend(records, trace_record{b.ptr, 0, 0, 0, kind_free, op < 17 ? b.thread : thread});
                live[j] = live.back();
                arrayRemoveSuffix(live);
            }
            arrayAppend(free_ptrs, b.ptr);
        }
    }
    return records;
}

void check_event_order(const replay_trace& recorded, const threaded_replay_trace& t)
{
    Array<u32> replay_threads{ValueInit, recorded.num_recorded_threads};
    for (u32 k = 0; k < t.threads.size(); k++)
        for (const replay_event& e : t.threads[k].events)
            replay_threads[e.recorded_thread] = k;
    Array<u32> num_done{ValueInit, t.threads.size()};
    for (const replay_event& e : recorded.events)
    {
        const u32 k = replay_threads[e.recorded_thread];
        const replay_event& x = t.threads[k].events[num_done[k]++];
        fm_assert(x.recorded_thread == e.recorded_thread && x.op == e.op && x.bytes == e.bytes);
        fm_assert(x.old_bytes == e.old_bytes && x.align_log2 == e.align_log2);
    }
    for (u32 k = 0; k < t.threads.size(); k++)
        fm_assert(num_done[k] == t.threads[k].events.size());
}

// Runs the threads' events in a random order that a replayer following divide_among_threads()'s rule could take.
void check_random_order(const replay_trace& recorded, const threaded_replay_trace& t, std::minstd_rand& rng)
{
    struct thread_state { u32 num_done = 0, num_finished_epochs = 0; };

    const u32 num_threads = (u32)t.threads.size(), num_epochs = (u32)t.threads[0].epoch_ends.size();
    // Element i is the size of the buffer in slot i, or -1.
    Array<i64> slots{DirectInit, t.num_slots, i64{-1}};
    Array<thread_state> states{ValueInit, num_threads};
    const auto is_waiting_for_epoch = [&](u32 k) {
        for (const thread_state& other : states)
            if (states[k].num_finished_epochs > other.num_finished_epochs + 1)
                return true;
        return false;
    };
    const auto finish_epochs = [&](u32 k) {
        thread_state& s = states[k];
        while (s.num_finished_epochs < num_epochs && !is_waiting_for_epoch(k) &&
               s.num_done == t.threads[k].epoch_ends[s.num_finished_epochs])
            s.num_finished_epochs++;
    };
    const auto run_next_event = [&](u32 k) {
        finish_epochs(k);
        thread_state& s = states[k];
        if (s.num_finished_epochs == num_epochs || is_waiting_for_epoch(k))
            return false;
        const replay_event& e = t.threads[k].events[s.num_done];
        const bool is_free = e.op == replay_op::free_bytes || e.op == replay_op::delete_object;
        const bool is_realloc = e.op == replay_op::realloc_bytes;
        if (is_free || is_realloc)
        {
            i64& bytes = slots[is_realloc ? e.old_slot : e.slot];
            if (bytes == -1)
                return false;
            fm_assert(bytes == (is_realloc ? e.old_bytes : e.bytes));
            bytes = -1;
        }
        if (!is_free)
        {
            fm_assert(slots[e.slot] == -1);
            slots[e.slot] = e.bytes;
        }
        s.num_done++;
        return true;
    };

    for (usize num_done = 0; num_done < recorded.events.size(); )
    {
        const u32 first = (u32)(rng() % num_threads), max_events = 1 + (u32)(rng() % 5000);
        u32 num_run = 0;
        // A thread that has no events left in an epoch can finish it only once others got far enough.
        for (u32 i = 0; i < num_threads * num_epochs && !num_run; i++)
            while (num_run < max_events && run_next_event((first + i) % num_threads))
                num_run++;
        fm_assert(num_run);
        num_done += num_run;
    }
    for (i64 bytes : slots)
        fm_assert(bytes == -1);
}

void test_events_divided_among_threads()
{
    std::minstd_rand rng{1};
    const replay_trace recorded = convert_trace(make_random_trace(rng, num_events_per_epoch * 5, 7));
    fm_assert(recorded.is_replayable && recorded.num_recorded_threads == 7 && recorded.num_unmatched_frees == 0);
    fm_assert(recorded.num_reallocations && recorded.num_freed_at_end);
    for (u32 num_threads : {1u, 2u, 3u, 9u})
    {
        const threaded_replay_trace t = divide_among_threads(recorded, num_threads);
        fm_assert(t.threads.size() == num_threads);
        fm_assert(t.num_frees == recorded.num_allocations + recorded.num_reallocations);
        fm_assert(t.num_recorded_cross_thread_frees);
        fm_assert(t.num_cross_thread_frees <= t.num_recorded_cross_thread_frees);
        fm_assert((t.num_cross_thread_frees != 0) == (num_threads != 1));
        check_event_order(recorded, t);
        for (u32 i = 0; i < 4; i++)
            check_random_order(recorded, t, rng);
    }
}

} // namespace

void Test::test_alloc_trace_replay()
{
    test_address_allocated_again_before_its_free();
    test_realloc_to_address_still_live();
    test_records_the_replayers_dont_support();
    test_events_divided_among_threads();
}

} // namespace floormat
