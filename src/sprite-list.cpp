#include "sprite-list.hpp"
#include "scratch-sprite-list.hpp"
#include "compat/scratch-buffer.inl"
#include <cr/GrowableArray.h>
#include <cr/Algorithms.h>

namespace floormat {

u32 SpriteList::size() const
{
    return (u32)Vertexes.size();
}

void SpriteList::reserve(u32 count)
{
    arrayReserve(Vertexes, count);
    arrayReserve(Depths, count);
}

void SpriteList::add(const Quads::vertexes& vertexes, u32 depth)
{
    arrayAppend(Vertexes, vertexes);
    arrayAppend(Depths, depth);
}

void SpriteList::assign(const ScratchSpriteList& list)
{
    const auto count = list.Vertexes.size();
    fm_debug_assert(count == list.Depths.size());
    arrayResize(Vertexes, NoInit, count);
    arrayResize(Depths, NoInit, count);
    Utility::copy({list.Vertexes.data(), count}, Vertexes);
    Utility::copy({list.Depths.data(), count}, Depths);
}

void SpriteList::clear()
{
    arrayClear(Vertexes);
    arrayClear(Depths);
}

ScratchSpriteList::ScratchSpriteList() noexcept = default;
ScratchSpriteList::~ScratchSpriteList() noexcept = default;

void ScratchSpriteList::add(const Quads::vertexes& vertexes, u32 depth)
{
    Vertexes.push_back(vertexes);
    Depths.push_back(depth);
}

} // namespace floormat
