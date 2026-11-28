#pragma once
#include <cr/Array.h>

namespace floormat::alloc_trace {

// Must match trace_record in bench/alloc-trace-shim/alloc-trace-shim.cpp.
struct trace_record { u64 ptr, old_ptr, bytes; u32 align, kind; };
static_assert(sizeof(trace_record) == 32);

enum : u32 { kind_new, kind_delete, kind_malloc, kind_calloc, kind_realloc, kind_free };

enum class replay_op : u8 { new_object, delete_object, malloc_bytes, calloc_bytes, realloc_bytes, free_bytes };

struct replay_event
{
    u32 bytes, old_bytes, slot, old_slot;
    replay_op op;
    u8 align_log2;
};

struct replay_trace
{
    Array<replay_event> events;
    u32 num_slots = 0, num_allocations = 0, num_reallocations = 0, num_unmatched_frees = 0, num_freed_at_end = 0;
    u64 max_live_bytes = 0;
    // False when a record has a kind, size or alignment that the replayers don't support.
    bool is_replayable = true;
};

replay_trace convert_trace(ArrayView<const trace_record> records);

} // namespace floormat::alloc_trace
