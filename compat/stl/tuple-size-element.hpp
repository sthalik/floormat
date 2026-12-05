#pragma once
#include <version>

#if defined _LIBCPP_VERSION && __has_include(<__tuple/tuple_size.h>) && __has_include(<__tuple/tuple_element.h>)
#  include <__tuple/tuple_element.h>
#  include <__tuple/tuple_size.h>
#elif defined __GLIBCXX__ && __has_include(<bits/utility.h>)
#  include <bits/utility.h>
#elifdef _MSVC_STL_VERSION
#  include <utility>
#else
#  include <tuple>
#endif
