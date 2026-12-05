#pragma once
#include "src/wall-atlas.hpp"
#include <cr/Array.h>
#include "json-fwd.hpp"

namespace floormat::Wall::detail {


[[nodiscard]] Array<Frame> read_all_frames(const nlohmann_json& jroot);
[[nodiscard]] Group read_group_metadata(const nlohmann_json& jgroup);
[[nodiscard]] Direction read_direction_metadata(const nlohmann_json& jroot, Direction_ dir);
Info read_info_header(const nlohmann_json& jroot);

void write_all_frames(nlohmann_json& jroot, ArrayView<const Frame> array);
void write_group_metadata(nlohmann_json& jgroup, const Group& val);
void write_direction_metadata(nlohmann_json& jdir, const Direction& dir);
void write_all_directions(nlohmann_json& jroot, const wall_atlas& a);
void write_info_header(nlohmann_json& jroot, const Info& info);
bool is_direction_defined(const Direction& dir);

} // namespace floormat::Wall::detail
