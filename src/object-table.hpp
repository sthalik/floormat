#pragma once
#include "compat/multi-level-table.hpp"
#include "compat/borrowed-ptr.h"

namespace floormat {

struct object;

namespace {
constexpr auto object_table_bits_first_level  = sizeof nullptr == 4 ? 18 : 17,
               object_table_bits_second_level = sizeof nullptr == 4 ? 19 : 18;
} // namespace

static_assert(sizeof(bptr<object>) == sizeof(usize));

constexpr inline mlt_params object_table_params = mlt_params{
    .levels = {
        { .bits = object_table_bits_first_level },
        { .bits = object_table_bits_second_level, .dynamic = true },
    },
    .top_source = mlt_source::superpage,
    .page_source = mlt_source::superpage,
    .free_empty = true,
}.validate();

using object_table = multi_level_table<bptr<object>, object_table_params>;

} // namespace floormat
