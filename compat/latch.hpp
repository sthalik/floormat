#pragma once
#include "defs.hpp"

namespace floormat {

// ThreadSanitizer can't see the acquire load in GCC 16.2's std::latch::wait() and reports false data races.
// https://gcc.gnu.org/bugzilla/show_bug.cgi?id=125659
class Latch final
{
    // Twice the count, plus 1 once a thread may be asleep. The last count_down() can't read a second
    // variable, because a thread leaving wait() may have destroyed the latch by then.
    volatile u32 _count_and_waiter_bit;

public:
    explicit Latch(u32 count) noexcept;
    fm_DISABLE_MOVE_COPY(Latch);

    void count_down(u32 n = 1) noexcept;
    [[nodiscard]] bool try_wait() const noexcept;
    void wait() noexcept;
    void arrive_and_wait(u32 n = 1) noexcept;
};

} // namespace floormat
