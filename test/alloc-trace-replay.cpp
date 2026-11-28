#include "app.hpp"
#include "bench/alloc-trace-replay.hpp"
#include "compat/assert.hpp"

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

} // namespace

void Test::test_alloc_trace_replay()
{
    test_address_allocated_again_before_its_free();
    test_realloc_to_address_still_live();
    test_records_the_replayers_dont_support();
}

} // namespace floormat
