#pragma once
#include <cr/String.h>
#include "json-fwd.hpp"

namespace nlohmann {

template<>
struct adl_serializer<Corrade::Containers::String> {
    static void to_json(floormat::nlohmann_json& j, const Corrade::Containers::String& val);
    static void from_json(const floormat::nlohmann_json& j, Corrade::Containers::String& val);
};

template<>
struct adl_serializer<Corrade::Containers::StringView> {
    static void to_json(floormat::nlohmann_json& j, Corrade::Containers::StringView val);
    static void from_json(const floormat::nlohmann_json& j, Corrade::Containers::StringView& val);
};

} // namespace nlohmann
