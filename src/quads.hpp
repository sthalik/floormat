#pragma once
#include <array>
#include <mg/Half.h>
#include <mg/Vector3.h>

namespace floormat { struct point; }

namespace floormat::Quads {

struct vertex {
    Vector3 position;
    Vector3 texcoords;
    u32 depth;
    // World units from position.xy to the point whose lightmap texel lights this vertex.
    Vector2s lightmap_sample_offset;
    Half ambient{}, light_coefficient{u16{0x3c00}}; // 0 and 1
};

// World units from a wall or scenery face's foot, outward, to the point where the face samples the lightmap.
// At 4 or less, the lightmap blur mixes in the shadow behind the face.
constexpr inline float lightmap_sample_point_distance_from_face = 6;

using index_type = UnsignedInt; // widen (e.g. UnsignedInt) to raise the per-buffer cap

constexpr inline u32 vertexes_per_quad = 4;
constexpr inline u32 indexes_per_quad  = 6;

using quad      = std::array<Vector3, vertexes_per_quad>;
using texcoords = std::array<Vector3, vertexes_per_quad>;
using indexes   = std::array<index_type, indexes_per_quad>;
using vertexes  = std::array<vertex, vertexes_per_quad>;
using depths    = std::array<u32, vertexes_per_quad>;

// 2^bits in uint64: a usize accumulator wraps to 0 for UnsignedInt on a 32-bit usize.
constexpr inline u64 max_quads_per_buffer =
    (u64{1} << (sizeof(index_type) * 8)) / vertexes_per_quad;

// Reorders horizontal-plane quads to CCW winding in NDC for GL_CCW face culling
constexpr inline std::array<u8, 4> ccw_order = { 1, 0, 3, 2 };

quad floor_quad(Vector3 center, Vector2 size);
indexes quad_indexes(usize N);
texcoords texcoords_at(Vector2ui pos, Vector2ui size, Vector2ui image_size);
texcoords texcoords_at(Vector2ui pos, Vector2ui size, Vector2ui image_size, bool mirror, bool rotated);

template<bool LR_1 = true, bool LR_2 = true, bool LR_3 = false, bool LR_4 = false>
depths depth_quad(point L, point R, i32 depth_offset);

vertexes make_vertexes(const quad& q, const texcoords& tc, const depths& d, Vector3 center = {});
vertexes make_vertexes(const quad& q, const texcoords& tc, u32 depth, Vector3 center = {});
void set_lightmap_sample_point(vertexes& v, Vector2 point);
void set_ambient_and_light_coefficient(vertexes& v, float ambient, float light_coefficient);

} // namespace floormat::Quads
