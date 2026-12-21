#pragma once
#include <cr/String.h>

namespace benchmark { class State; }

namespace floormat::alloc_trace {

struct trace_recorder
{
    void (*start)(const char* path);
    void (*stop)();
    String path;
};

// Returns nulls and skips state unless FLOORMAT_ALLOC_TRACE_DIR is set and LD_PRELOAD holds the library
// that the floormat-benchmark-alloc-trace-shim target builds.
trace_recorder find_trace_recorder(benchmark::State& state, StringView workload);

} // namespace floormat::alloc_trace
