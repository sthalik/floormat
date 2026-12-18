#pragma once
#include "hash-impl.hpp"
#include <cr/StringView.h>

namespace floormat {

using xxHash::hash_buf;

struct hash_string_view { [[nodiscard]] static CORRADE_ALWAYS_INLINE usize operator()(StringView str) noexcept; };
usize hash_string_view::operator()(StringView str) noexcept { return hash_buf(str.data(), str.size()); }

} // namespace floormat
