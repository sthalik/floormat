#pragma once

#if defined __GNUG__ || defined __clang__
#pragma GCC system_header
#elifdef _MSC_VER
#pragma system_header
#endif

#define XXH_IMPLEMENTATION
#define XXH_STATIC_LINKING_ONLY
#define XXH_INLINE_ALL

#include "xxhash.h"
