#pragma once
#include "scratch-buffer.hpp"

namespace floormat {

// Returns buffer.data(), a null-terminated string.
const wchar_t* utf8_to_utf16(ScratchBuffer<wchar_t>& buffer, StringView text);

} // namespace floormat
