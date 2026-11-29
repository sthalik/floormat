#pragma once
#include <cstdint>

// Only standard headers, since alloc-trace-shim.cpp includes this and may not depend on floormat or Corrade.
namespace floormat::alloc_trace {

struct trace_record { std::uint64_t ptr, old_ptr, bytes; std::uint32_t align, kind; };
static_assert(sizeof(trace_record) == 32);

enum : std::uint32_t { kind_new, kind_delete, kind_malloc, kind_calloc, kind_realloc, kind_free };

} // namespace floormat::alloc_trace
