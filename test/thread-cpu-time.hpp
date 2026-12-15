#pragma once

namespace floormat::Test {

// Returns the calling thread's CPU time, in cycles on Windows and in nanoseconds elsewhere.
u64 thread_cpu_time();
// Returns thread_cpu_time() units per second of busy work. Keeps the fastest of three runs, since a run
// preempted midway reads low.
double cpu_time_rate();

} // namespace floormat::Test
