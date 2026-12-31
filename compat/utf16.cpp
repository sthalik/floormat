#ifdef _WIN32
#include "utf16.hpp"
#include <cwchar>
#include <cr/ArrayView.h>
#include <cr/StringView.h>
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

StringView utf16_to_utf8(ScratchBuffer<char>& buffer, ArrayView<const wchar_t> text)
{
    // A surrogate pair takes 4 bytes, any other UTF-16 code unit at most 3.
    const auto size = (u32)text.size(), max_length = size * 3;
    buffer.resize(NoInit, max_length);

    // WideCharToMultiByte() fails on empty input.
    if (size > 0)
    {
        const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)size,
                                               buffer.data(), (int)max_length, nullptr, nullptr);
        buffer.resize(NoInit, (u32)length);
    }

    return buffer;
}

StringView utf16_to_utf8(ScratchBuffer<char>& buffer, const wchar_t* text)
{
    return utf16_to_utf8(buffer, ArrayView<const wchar_t>{text, std::wcslen(text)});
}

} // namespace floormat
#endif
