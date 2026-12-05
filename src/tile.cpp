#include "tile.hpp"
#include "tile-constants.hpp"
#include "chunk.hpp"

namespace floormat {

static_assert(iTILE_SIZE2 == Vector2i{tile_size_xy});
static_assert(iTILE_SIZE == Vector3i{tile_size_xy, tile_size_xy, tile_size_z});
static_assert(iTILE_SIZE2.x() == iTILE_SIZE2.y()); // no avoiding it with rotations
static_assert(tile_size_xy % 2 == 0);

bool operator==(const tile_proto& a, const tile_proto& b) noexcept {
    if (const auto &A = a.ground(), &B = b.ground(); A != B)
        return false;
    if (const auto &A = a.wall_north(), &B = b.wall_north(); A != B)
        return false;
    if (const auto &A = a.wall_west(), &B = b.wall_west(); A != B)
        return false;
    return true;
};

tile_image_proto tile_proto::ground() const noexcept     { return { ground_atlas, ground_variant         }; }
wall_image_proto tile_proto::wall_north() const noexcept { return { wall_north_atlas, wall_north_variant }; }
wall_image_proto tile_proto::wall_west() const noexcept  { return { wall_west_atlas, wall_west_variant   }; }

tile_ref::tile_ref(const class chunk& c, u8 i) noexcept : _chunk{&c}, i{i} {}

tile_image_ref tile_ref::ground() const noexcept
{
    if (!_chunk->_ground) [[unlikely]]
        return {};
    return { _chunk->_ground->atlases[i].get(), _chunk->_ground->variants[i] };
}

wall_image_ref tile_ref::wall_north() const noexcept
{
    if (!_chunk->_walls) [[unlikely]]
        return {};
    return { _chunk->_walls->atlases[i*2+0].get(), _chunk->_walls->variants[i*2+0] };
}

wall_image_ref tile_ref::wall_west() const noexcept
{
    if (!_chunk->_walls) [[unlikely]]
        return {};
    return { _chunk->_walls->atlases[i*2+1].get(), _chunk->_walls->variants[i*2+1] };
}

const ground_atlas* tile_ref::ground_atlas() const noexcept
{
    if (!_chunk->_ground)
        return nullptr;
    return _chunk->_ground->atlases[i].get();
}

const wall_atlas* tile_ref::wall_north_atlas() const noexcept
{
    if (!_chunk->_walls)
        return nullptr;
    return _chunk->_walls->atlases[i*2+0].get();
}

const wall_atlas* tile_ref::wall_west_atlas() const noexcept
{
    if (!_chunk->_walls)
        return nullptr;
    return _chunk->_walls->atlases[i*2+1].get();
}

tile_ref::operator tile_proto() const noexcept
{
    tile_proto p;
    if (_chunk->_ground)
    {
        p.ground_atlas   = _chunk->_ground->atlases[i];
        p.ground_variant = _chunk->_ground->variants[i];
    }
    if (_chunk->_walls)
    {
        p.wall_north_atlas   = _chunk->_walls->atlases[i*2+0];
        p.wall_west_atlas    = _chunk->_walls->atlases[i*2+1];
        p.wall_north_variant = _chunk->_walls->variants[i*2+0];
        p.wall_west_variant  = _chunk->_walls->variants[i*2+1];
    }
    return p;
}

const chunk& tile_ref::chunk() const noexcept { return *_chunk; }

usize tile_ref::index() const noexcept { return i; }

bool operator==(const tile_ref& a, const tile_ref& b) noexcept
{
    if (a._chunk == b._chunk && a.i == b.i)
        return true;
    else
        return a.ground()     == b.ground() &&
               a.wall_north() == b.wall_north() &&
               a.wall_west()  == b.wall_west();
}

} // namespace floormat
