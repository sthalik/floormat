#include "app.hpp"
#include "compat/assert.hpp"
#include "compat/exception.inl"
#include <mg/Vector2.h>

namespace floormat {

void Test::test_soft_assert()
{
    const auto is_less = [](Vector2i a, Vector2i b) {
        try
        {
            fm_soft_assert(a < b);
        }
        catch (const exception&)
        {
            return false;
        }
        return true;
    };

    fm_assert(is_less({1, 2}, {3, 4}));
    fm_assert(!is_less({3, 2}, {3, 4}));
    fm_assert(!is_less({1, 4}, {3, 4}));
    fm_assert(!is_less({3, 4}, {3, 4}));
}

} // namespace floormat
