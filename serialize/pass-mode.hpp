#pragma once
#include "src/pass-mode.hpp"

namespace floormat::lisp { struct item; class writer; }

namespace floormat {

struct lisp_file;

void read_value(const lisp_file& file, const lisp::item& x, pass_mode& value) noexcept(false);
void write_value(lisp::writer& writer, pass_mode value) noexcept(false);

} // namespace floormat
