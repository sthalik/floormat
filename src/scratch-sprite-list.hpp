#pragma once
#include "compat/scratch-buffer.hpp"
#include "quads.hpp"

namespace floormat {

struct ScratchSpriteList
{
    ScratchBuffer<Quads::vertexes> Vertexes;
    ScratchBuffer<u32> Depths;

    void add(const Quads::vertexes& vertexes, u32 depth);

    ScratchSpriteList() noexcept;
    ~ScratchSpriteList() noexcept;
};

} // namespace floormat
