#pragma once
#include "src/pass-mode.hpp"
#include "compat/borrowed-ptr.h"
#include <cr/String.h>
#include <mg/Vector2.h>

namespace floormat {

class ground_atlas;

struct ground_cell
{
    bptr<ground_atlas> atlas;
    String name;
    Vector2ub size;
    pass_mode pass = pass_mode::pass;

    static Array<ground_cell> load_atlas_list();
};

} // namespace floormat
