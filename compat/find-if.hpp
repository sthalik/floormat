#pragma once
#include "invoke.hpp"

namespace floormat {

template<typename I, typename S, typename Pred>
constexpr I find_if(I first, S last, Pred&& pred)
{
    for (; first != last; ++first)
        if (invoke(pred, *first))
            return first;
    return first;
}

} // namespace floormat
