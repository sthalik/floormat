#pragma once
#include "src/pass-mode.hpp"
#include "json-fwd.hpp"

namespace floormat::lisp { struct item; class writer; }

namespace floormat {

struct lisp_file;

void read_value(const lisp_file& file, const lisp::item& x, pass_mode& value) noexcept(false);
void write_value(lisp::writer& writer, pass_mode value) noexcept(false);

} // namespace floormat

namespace nlohmann {

template<>
struct adl_serializer<floormat::pass_mode> {
    static void to_json(floormat::nlohmann_json& j, floormat::pass_mode val);
    static void from_json(const floormat::nlohmann_json& j, floormat::pass_mode& val);
};

} // namespace nlohmann
