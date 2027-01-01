#pragma once
#include "serialize/lisp-helper.hpp"
#include "compat/exception.inl"

namespace floormat::Test {

// Returns what reading a T from text throws, or an empty string when it throws nothing.
template<typename T> String definition_error(StringView text)
{
    try
    {
        (void)lisp_helper::from_lisp<T>(lisp_file{"file"_s, text});
        return {};
    }
    catch (const exception& e)
    {
        return e.what();
    }
}

} // namespace floormat::Test
