#pragma once
#include "src/anim.hpp"
#include "lisp-helper.hpp"

namespace floormat {

void read_value(const lisp_file& file, const lisp::item& x, anim_def& value) noexcept(false);
void write_value(lisp::writer& writer, const anim_def& value) noexcept(false);

} // namespace floormat
