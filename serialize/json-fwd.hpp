#pragma once
#include "compat/slab-allocator.hpp"
#include "compat/slab-allocator-std.hpp"
#include <nlohmann/json_fwd.hpp>

namespace floormat {

struct json_tag;

extern constinit slab::memory_resource<json_tag> json_memory_resource;

template<>
constexpr inline slab::memory_resource<json_tag>* slab::global_resource<slab::memory_resource<json_tag>> =
    &json_memory_resource;

template<typename T>
using json_allocator = slab::std_allocator<T, slab::memory_resource<json_tag>>;

// json_memory_resource is single_threaded, so no two threads may create, change or destroy values at once.
using nlohmann_json = nlohmann::basic_json<std::map, std::vector,
                                           std::basic_string<char, std::char_traits<char>, json_allocator<char>>,
                                           bool, std::int64_t, std::uint64_t, double, json_allocator,
                                           nlohmann::adl_serializer, std::vector<u8, json_allocator<u8>>>;

} // namespace floormat
