#pragma once
#include "integer-types.hpp"

namespace floormat {

// Returns the calling thread's ID, which is nonzero.
// Unlike std::thread::id, an ID isn't reused after its thread exits.
u64 curthread_id() noexcept;

} // namespace floormat
