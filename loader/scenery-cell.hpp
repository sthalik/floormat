#pragma once
#include "src/scenery-proto.hpp"
#include <cr/String.h>
#include <cr/Optional.h>

namespace floormat {

struct scenery_cell final
{
    String name, atlas_name;
    // r is rotation_COUNT for the atlas's first rotation, which is known only once the atlas is loaded.
    scenery_proto proto_without_atlas;
    Optional<scenery_proto> proto;

    static Array<scenery_cell> load_atlas_list();
};

} // namespace floormat
