#pragma once
#include <cstdint>

// Only standard headers, since alloc-trace-shim.cpp includes this and may not depend on floormat or Corrade.
namespace floormat::alloc_trace {

// thread numbers the calling thread from 0, or is 0 when the recorder doesn't tell threads apart.
struct trace_record { std::uint64_t ptr, old_ptr, bytes; std::uint32_t align; std::uint16_t kind, thread = 0; };
static_assert(sizeof(trace_record) == 32);

enum : std::uint16_t { kind_new, kind_delete, kind_malloc, kind_calloc, kind_realloc, kind_free };

} // namespace floormat::alloc_trace
