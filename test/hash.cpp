#include "app.hpp"
#include "compat/hash.hpp"
#include "compat/array-size.hpp"
#include "compat/zip.hpp"
#include <cr/StringView.h>

namespace floormat {

namespace {

void test_simple()
{
    constexpr StringView list[] = {
        "foo"_s, "bar"_s, "bar\0"_s, "bar2"_s, "baz"_s,
        "The quick brown fox jumps over the lazy dog"_s,
        "The quick brown fox jumps over the lazy cog"_s,
    };
    constexpr auto size = array_size(list);

    usize hashes[size] = {};
    for (auto& [h, s] : zip(hashes, list))
        h = hash_buf(s.data(), s.size());

    for (auto i = 0uz; i < size; i++)
        for (auto j = i+1; j < size; j++)
        {
            if (hashes[i] == hashes[j])
                fm_abort("hash collision between '%s' and '%s': 0x%p",
                    list[i].data(), list[j].data(), (void*)hashes[i]);
        }
}

} // namespace

void Test::test_hash()
{
    test_simple();
}

} // namespace floormat
