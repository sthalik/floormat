#include "slab-allocator-common.hpp"
#include "compat/assert.hpp"
#include "random/random.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <cr/Array.h>
#if fm_ASAN
#include "compat/asan-allocator-interface.hpp"
#include <sanitizer/asan_interface.h>
#endif

namespace floormat::slab_test {

namespace {

constexpr u64 stamp_multiplier = 0x9e3779b97f4a7c15;
constexpr u32 pattern_period = 256;

// A pattern's byte i depends only on i % 256. A memcpy() or memcmp() of 256 bytes makes one TSan call,
// where a byte loop would make one per byte.
std::array<char, pattern_period> first_pattern_bytes(u32 serial)
{
    const u64 serial_hash = Random::mix(serial);
    std::array<char, pattern_period> ret;
    for (u32 i = 0; i < pattern_period; i++)
        ret[i] = (char)((serial_hash >> i % 8 * 8) + i * 7);
    return ret;
}

} // namespace

#if fm_ASAN
bool is_poisoned(const void* p) { return __asan_address_is_poisoned(p) != 0; }
bool is_owned_by_asan_allocator(const void* p) { return __sanitizer_get_ownership(p) != 0; }
#endif

void write_stamp(stamped_buffer& b, u32 serial)
{
    b.words[0] = serial;
    for (u32 i = 1; i < 8; i++)
        b.words[i] = serial * stamp_multiplier + i;
}

u32 read_stamp(const stamped_buffer& b)
{
    for (u32 i = 1; i < 8; i++)
        fm_assert(b.words[i] == b.words[0] * stamp_multiplier + i);
    return (u32)b.words[0];
}

void write_stamp(stamped_12_byte_buffer& b, u32 serial)
{
    b.words[0] = serial;
    for (u32 i = 1; i < 3; i++)
        b.words[i] = (u32)(serial * stamp_multiplier + i);
}

u32 read_stamp(const stamped_12_byte_buffer& b)
{
    for (u32 i = 1; i < 3; i++)
        fm_assert(b.words[i] == (u32)(b.words[0] * stamp_multiplier + i));
    return b.words[0];
}

void write_pattern(char* p, u32 bytes, u32 serial)
{
    const auto first_bytes = first_pattern_bytes(serial);
    for (u32 i = 0; i < bytes; i += pattern_period)
        std::memcpy(p + i, first_bytes.data(), std::min(bytes - i, pattern_period));
}

bool has_pattern(const char* p, u32 bytes, u32 serial)
{
    const auto first_bytes = first_pattern_bytes(serial);
    for (u32 i = 0; i < bytes; i += pattern_period)
        if (std::memcmp(p + i, first_bytes.data(), std::min(bytes - i, pattern_period)) != 0)
            return false;
    return true;
}

void check_buffers(ArrayView<char* const> buffers, u32 bytes, std::source_location location)
{
    Array<uptr> addresses{NoInit, buffers.size()};
    for (u32 i = 0; i < buffers.size(); i++)
    {
        if (!buffers[i] || (uptr)buffers[i] % 16 != 0)
            fm_abort("called from %s:%u: buffer %u at %p is null or not 16-byte aligned",
                     location.file_name(), (unsigned)location.line(), i, (void*)buffers[i]);
        addresses[i] = (uptr)buffers[i];
    }
    std::sort(addresses.begin(), addresses.end());
    for (u32 i = 1; i < addresses.size(); i++)
        if (addresses[i - 1] + bytes > addresses[i])
            fm_abort("called from %s:%u: %u-byte buffers at %p and %p overlap",
                     location.file_name(), (unsigned)location.line(), bytes,
                     (void*)addresses[i - 1], (void*)addresses[i]);
}

void shuffle(ArrayView<u32> values, u64 seed)
{
    u64 x = seed;
    for (u32 k = (u32)values.size(); k-- > 1; )
    {
        x = x * 6364136223846793005 + 1442695040888963407;
        const u32 j = (u32)((x >> 32) % (k + 1));
        const u32 tmp = values[k];
        values[k] = values[j];
        values[j] = tmp;
    }
}

} // namespace floormat::slab_test
