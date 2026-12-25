#include "app.hpp"
#include "compat/crc64.hpp"
#include <cr/StringView.h>
#include <bit>

namespace floormat::Test {

namespace {

u64 crc64(u64 init, StringView str)
{
    u64 crc = init;
    crc = Hash::crc64_update(crc, str.data(), str.size());

    return crc;
}

// Computes the CRC one bit at a time with the ECMA-182 polynomial, without the library's tables.
u64 crc64_bit_by_bit(u64 crc, const u8* data, usize size)
{
    for (usize i = 0; i < size; i++)
    {
        crc ^= u64{data[i]} << 56;
        for (u32 bit = 0; bit < 8; bit++)
            crc = (crc << 1) ^ (crc >> 63 ? 0x42f0e1eba9ea3693ULL : 0);
    }
    return crc;
}

void test_offsets_and_sizes()
{
    alignas(8) u8 data[256];
    for (u32 i = 0; i < 256; i++)
        data[i] = u8(i*167 + 13);

    for (usize offset = 0; offset < 8; offset++)
        for (usize size = 0; offset + size <= 256; size++)
        {
            const auto crc = Hash::crc64_update(Hash::CRC64_INITIALIZER, data + offset, size);
            fm_assert(crc == crc64_bit_by_bit(Hash::CRC64_INITIALIZER, data + offset, size));
        }
}

} // namespace

void test_crc64()
{
    test_offsets_and_sizes();
    {
        constexpr u64 expected =  0x6C40DF5F0B497347;

        {u64 crc = Hash::CRC64_INITIALIZER;
         crc = crc64(crc, "123456789"_s);
         fm_assert(crc == expected);}

        {u64 crc = Hash::CRC64_INITIALIZER;
         crc = crc64(crc, "123"_s);
         crc = crc64(crc, "456789"_s);
         fm_assert(crc == expected);}
    }
}

} // namespace floormat::Test
