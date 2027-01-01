#pragma once
#include "compat/integer-types.hpp"

namespace floormat::Serialize {

// ---------- proto versions ----------
// 19: see old-savegame.cpp
// 20: complete rewrite
// 21: oops, forgot the object counter
// 22: add object::speed
// 23: switch object::delta to 32-bit
// 24: switch object::offset_frac from Vector2us to u16
// 25: add hole objects
// 26: add checksum
// 27: add light radius
// 28: no longer tolerate bbox_size as an odd number
// 29: add critter::anim_speed
// 30: allow bbox_size as an odd number
// 31: drop critter::offset_frac, store object::delta in ns
// 32: add world frame number and game time
// 33: move anim and scenery atlases under art/
// 34: store chunk z as unsigned points above chunk_z_min, move z_offset from hole to object
// 35: add object::light_coefficient
inline constexpr u16 proto_version = 35;
inline constexpr u16 proto_version_min = 20;

} // namespace floormat::Serialize
