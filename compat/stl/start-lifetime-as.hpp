#pragma once
#include <version>

#if defined __GLIBCXX__ && __has_include(<bits/stl_construct.h>)
#  include <bits/stl_construct.h>
#elif defined __clang__
#  warning "std::start_lifetime_as_array works with clang now; use the STL internal header, not <memory>"
#  include <memory>
#else
#  include <memory>
#endif
