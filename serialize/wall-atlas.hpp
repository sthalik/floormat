#pragma once
#include "src/wall-atlas.hpp"
#include "lisp-helper.hpp"

namespace floormat {

void read_value(const lisp_file& file, const lisp::item& x, wall_atlas_def& atlas) noexcept(false);

} // namespace floormat

namespace floormat::Wall::detail {

bool is_direction_defined(const Direction& dir);

} // namespace floormat::Wall::detail
