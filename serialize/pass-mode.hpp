#pragma once
#include "src/pass-mode.hpp"
#include "json-fwd.hpp"

namespace nlohmann {

template<>
struct adl_serializer<floormat::pass_mode> {
    static void to_json(floormat::nlohmann_json& j, floormat::pass_mode val);
    static void from_json(const floormat::nlohmann_json& j, floormat::pass_mode& val);
};

} // namespace nlohmann
