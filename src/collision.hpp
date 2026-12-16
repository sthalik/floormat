#pragma once

namespace floormat {

enum class collision_type : unsigned char {
    none, object, geometry,
};

constexpr inline usize collision_data_BITS = 60;
constexpr inline u64 collision_data_id_mask = (u64{1} << collision_data_BITS) - 1;

struct collision_data final {
    u64 type : 2;
    u64 pass : 2;
    u64 id   : collision_data_BITS;

    bool operator==(const collision_data&) const noexcept;
};

} // namespace floormat
