#pragma once

namespace floormat::lisp { struct item; }

namespace floormat {

struct lisp_file;
struct scenery_cell;

void read_value(const lisp_file& file, const lisp::item& x, scenery_cell& cell) noexcept(false);

} // namespace floormat
