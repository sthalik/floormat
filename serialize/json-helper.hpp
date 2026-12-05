#pragma once
#include "json-fwd.hpp"
#include <nlohmann/json.hpp>
#include <cr/StringView.h>

namespace floormat {

struct json_helper final {
    template<typename T> static T from_json(StringView pathname) noexcept(false);
    template<typename T> static void to_json(const T& self, StringView pathname) noexcept(false);
    static nlohmann_json from_json_(StringView pathname) noexcept(false);
    static void to_json_(const nlohmann_json& j, StringView pathname) noexcept(false);

private:
    static void assert_on_first_caller_thread() noexcept;
};

template<typename T> T json_helper::from_json(StringView pathname) noexcept(false) { return from_json_(pathname); }

template<typename T> void json_helper::to_json(const T& self, StringView pathname) noexcept(false)
{
    // nlohmann_json(self) allocates from json_memory_resource, so check the thread before it.
    assert_on_first_caller_thread();
    to_json_(nlohmann_json(self), pathname);
}

} // namespace floormat
