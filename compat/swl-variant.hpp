#pragma once

// swl uses std::is_trivial_v, deprecated in C++26.
#if defined __GNUG__ || defined __clang__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

#include <swl/variant.hpp>

#if defined __GNUG__ || defined __clang__
#pragma GCC diagnostic pop
#endif
