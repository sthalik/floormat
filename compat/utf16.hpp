#pragma once
#include "scratch-buffer.hpp"

namespace floormat {

// Returns buffer.data(), a null-terminated string.
const wchar_t* utf8_to_utf16(ScratchBuffer<wchar_t>& buffer, StringView text);

// Returns the contents of buffer, a null-terminated string.
StringView utf16_to_utf8(ScratchBuffer<char>& buffer, ArrayView<const wchar_t> text);
// text must be null-terminated.
StringView utf16_to_utf8(ScratchBuffer<char>& buffer, const wchar_t* text);

} // namespace floormat
