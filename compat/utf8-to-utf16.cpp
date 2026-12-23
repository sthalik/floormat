#ifdef _WIN32
#include "utf8-to-utf16.hpp"
#include "scratch-buffer.inl"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace floormat {

const wchar_t* utf8_to_utf16(ScratchBuffer<wchar_t>& buffer, StringView text)
{
    // No text has more UTF-16 code units than UTF-8 bytes.
    const auto size = (u32)text.size();
    buffer.resize(NoInit, size);

    // MultiByteToWideChar() fails on empty input.
    if (size > 0)
    {
        const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)size, buffer.data(), (int)size);
        buffer.resize(NoInit, (u32)length);
    }

    return buffer.data();
}

} // namespace floormat
#endif
