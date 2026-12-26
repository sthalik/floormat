#include "alloc-trace-replay.hpp"
#include <algorithm>
#include <bit>
#include <cr/GrowableArray.h>
#include <cr/Optional.h>

namespace floormat::alloc_trace {

namespace {

struct live_buffer
{
    u32 slot, bytes;
    u16 thread;
    u8 align_log2;
    bool is_object;
};

u8 align_log2_of(u64 align)
{
    return align > 16 ? (u8)std::countr_zero(align) : 4;
}

} // namespace

replay_trace convert_trace(ArrayView<const trace_record> records)
{
    replay_trace t;
    arrayReserve(t.events, records.size() + 1024);
    Array<u64> addresses;
    arrayReserve(addresses, 2 * records.size());
    for (const trace_record& r : records)
    {
        arrayAppend(addresses, r.ptr);
        arrayAppend(addresses, r.old_ptr);
    }
    std::sort(addresses.begin(), addresses.end());
    arrayRemoveSuffix(addresses, (usize)(addresses.end() - std::unique(addresses.begin(), addresses.end())));
    // live_buffers[i] holds the buffer at addresses[i] while it is live.
    Array<Optional<live_buffer>> live_buffers{ValueInit, addresses.size()};
    const auto live_buffer_at = [&](u64 ptr) -> Optional<live_buffer>& {
        const u64* const it = std::lower_bound(addresses.begin(), addresses.end(), ptr);
        return live_buffers[(usize)(it - addresses.begin())];
    };
    Array<u32> free_slots;
    arrayReserve(free_slots, 1024);
    u64 live_bytes = 0;

    const auto take_slot = [&] {
        if (free_slots.isEmpty())
            return t.num_slots++;
        else
        {
            const u32 slot = free_slots.back();
            arrayRemoveSuffix(free_slots);
            return slot;
        }
    };
    const auto remove_buffer = [&](const live_buffer& b, u16 thread) {
        const replay_op op = b.is_object ? replay_op::delete_object : replay_op::free_bytes;
        arrayAppend(t.events, replay_event{b.bytes, 0, b.slot, 0, thread, op, b.align_log2});
        arrayAppend(free_slots, b.slot);
        live_bytes -= b.bytes;
    };
    // The trace misses other threads' frees, so an address allocated again may still be live here.
    const auto remove_stale_buffer = [&](Optional<live_buffer>& b) {
        if (b)
        {
            remove_buffer(*b, b->thread);
            b = NullOpt;
        }
    };
    const auto add_buffer = [&](u64 ptr, u64 bytes, u64 align, replay_op op, u16 thread) {
        const u8 align_log2 = align_log2_of(align);
        if (op == replay_op::malloc_bytes && align_log2 > 4)
            op = replay_op::new_object;
        Optional<live_buffer>& b = live_buffer_at(ptr);
        remove_stale_buffer(b);
        const u32 slot = take_slot();
        b = live_buffer{slot, (u32)bytes, thread, align_log2, op == replay_op::new_object};
        arrayAppend(t.events, replay_event{(u32)bytes, 0, slot, 0, thread, op, align_log2});
        t.num_allocations++;
        live_bytes += bytes;
        t.max_live_bytes = std::max(t.max_live_bytes, live_bytes);
    };
    const auto free_buffer = [&](u64 ptr, u16 thread) {
        if (!ptr)
            return;
        Optional<live_buffer>& b = live_buffer_at(ptr);
        if (!b)
            t.num_unmatched_frees++;
        else
        {
            remove_buffer(*b, thread);
            b = NullOpt;
        }
    };

    for (const trace_record& r : records)
    {
        if (r.bytes > (u32)-1 || r.align > 16 && (!std::has_single_bit(r.align) || r.align > 8192))
        {
            t.is_replayable = false;
            return t;
        }
        t.num_recorded_threads = std::max(t.num_recorded_threads, r.thread + 1u);
        switch (r.kind)
        {
        case kind_new:
            if (r.ptr)
                add_buffer(r.ptr, r.bytes, r.align, replay_op::new_object, r.thread);
            break;
        case kind_malloc:
            if (r.ptr)
                add_buffer(r.ptr, r.bytes, r.align, replay_op::malloc_bytes, r.thread);
            break;
        case kind_calloc:
            if (r.ptr)
                add_buffer(r.ptr, r.bytes, 0, replay_op::calloc_bytes, r.thread);
            break;
        case kind_delete:
        case kind_free:
            free_buffer(r.ptr, r.thread);
            break;
        case kind_realloc: {
            Optional<live_buffer>* const old_buffer = r.old_ptr ? &live_buffer_at(r.old_ptr) : nullptr;
            if (!r.ptr)
            {
                if (r.old_ptr && !r.bytes)
                    free_buffer(r.old_ptr, r.thread);
            }
            else if (!old_buffer || !*old_buffer)
            {
                t.num_unmatched_frees += r.old_ptr != 0;
                add_buffer(r.ptr, r.bytes, 0, replay_op::malloc_bytes, r.thread);
            }
            else if ((*old_buffer)->is_object || (*old_buffer)->align_log2 > 4)
            {
                const live_buffer old = **old_buffer;
                *old_buffer = NullOpt;
                remove_buffer(old, r.thread);
                add_buffer(r.ptr, r.bytes, 0, replay_op::malloc_bytes, r.thread);
            }
            else
            {
                const live_buffer old = **old_buffer;
                *old_buffer = NullOpt;
                Optional<live_buffer>& b = live_buffer_at(r.ptr);
                remove_stale_buffer(b);
                const u32 slot = take_slot();
                arrayAppend(t.events, replay_event{(u32)r.bytes, old.bytes, slot, old.slot, r.thread,
                                                   replay_op::realloc_bytes, 4});
                arrayAppend(free_slots, old.slot);
                b = live_buffer{slot, (u32)r.bytes, r.thread, 4, false};
                live_bytes += r.bytes - old.bytes;
                t.max_live_bytes = std::max(t.max_live_bytes, live_bytes);
                t.num_reallocations++;
            }
            break;
        }
        default:
            t.is_replayable = false;
            return t;
        }
    }

    Array<live_buffer> left;
    arrayReserve(left, 16);
    for (const Optional<live_buffer>& b : live_buffers)
        if (b)
            arrayAppend(left, *b);
    std::sort(left.begin(), left.end(), [](const live_buffer& a, const live_buffer& b) { return a.slot < b.slot; });
    for (const live_buffer& b : left)
        remove_buffer(b, b.thread);
    t.num_freed_at_end = (u32)left.size();
    return t;
}

} // namespace floormat::alloc_trace
