#pragma once
#include "alloc-trace-record.hpp"
#include <cr/Array.h>

namespace floormat::alloc_trace {

enum class replay_op : u8 { new_object, delete_object, malloc_bytes, calloc_bytes, realloc_bytes, free_bytes };

struct replay_event
{
    u32 bytes, old_bytes, slot, old_slot;
    u16 recorded_thread;
    replay_op op;
    u8 align_log2;
};

struct replay_trace
{
    Array<replay_event> events;
    u32 num_slots = 0, num_allocations = 0, num_reallocations = 0, num_unmatched_frees = 0, num_freed_at_end = 0;
    u32 num_recorded_threads = 1;
    u64 max_live_bytes = 0;
    // False when a record has a kind, size or alignment that the replayers don't support.
    bool is_replayable = true;
};

replay_trace convert_trace(ArrayView<const trace_record> records);

constexpr inline u32 num_events_per_epoch = 1 << 14;

struct replay_thread
{
    Array<replay_event> events;
    // The thread's events of epoch i end before events[epoch_ends[i]].
    Array<u32> epoch_ends;
};

struct threaded_replay_trace
{
    Array<replay_thread> threads;
    u32 num_slots = 0, num_frees = 0;
    // Frees by a thread that didn't allocate the buffer, among the recorded threads and among the replay threads.
    u32 num_recorded_cross_thread_frees = 0, num_cross_thread_frees = 0;
};

// Divides t's events among num_threads threads, and in file order into epochs. A slot emptied in epoch i is filled
// again from epoch i + 2 on, so a thread may start epoch i + 2 only after all threads have finished epoch i.
threaded_replay_trace divide_among_threads(const replay_trace& t, u32 num_threads);

} // namespace floormat::alloc_trace
