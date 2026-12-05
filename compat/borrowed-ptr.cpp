#include "borrowed-ptr.inl"
#include "assert.hpp"
#include "thread-id.hpp"

namespace floormat::detail::bptr {

template struct control_block<non_atomic_refcount>;

} // namespace floormat::detail::bptr

namespace floormat::bptr_policy {

void thread_check(thread_check_state& s) noexcept
{
    const u64 id = curthread_id();
    if (!s.owner_thread_id)
        s.owner_thread_id = id;
    else
        fm_assert(s.owner_thread_id == id);
}

void no_stats::block_allocated() noexcept {}
void no_stats::block_deallocated() noexcept {}
void no_stats::object_constructed() noexcept {}
void no_stats::object_disposed() noexcept {}
void no_stats::copied() noexcept {}
void no_stats::released() noexcept {}

} // namespace floormat::bptr_policy

namespace floormat {

bptr_base::~bptr_base() noexcept = default;
bptr_base::bptr_base() noexcept = default;
bptr_base::bptr_base(const bptr_base&) noexcept = default;
bptr_base::bptr_base(bptr_base&&) noexcept = default;
bptr_base& bptr_base::operator=(const bptr_base&) noexcept = default;
bptr_base& bptr_base::operator=(bptr_base&&) noexcept = default;

} // namespace floormat
