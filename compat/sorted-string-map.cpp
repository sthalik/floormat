#include "sorted-string-map.hpp"
#include "heap-array.inl"
#include "assert.hpp"
#include "defs.hpp"
#include "lower-bound.hpp"
#include "move.hpp"
#include <cstring>
#include <cr/Math.h>

namespace floormat::detail::sorted_string_map {

namespace {

constexpr u32 min_array_capacity = 8, min_string_buffer_capacity = 64;

u32 new_capacity(u32 capacity, u32 needed, u32 minimum)
{
    const auto capacity_times_1_5 = (u32)Utility::min((u64)capacity + capacity/2, (u64)(u32)-1);
    return Utility::max(Utility::max(capacity_times_1_5, needed), minimum);
}

} // namespace

Strings::Strings() noexcept:
    string_buffer{}, offsets_array{},
    string_buffer_length{}, array_size{}
{
}

Strings::Strings(const Strings& other): Strings{}
{
    if (other.array_size > 0)
    {
        string_buffer = HeapArray<char[]>{DefaultInit, other.string_buffer_length};
        const usize num_offsets = usize{other.array_size} + 1;
        offsets_array = HeapArray<u32[]>{DefaultInit, num_offsets};
        std::memcpy(string_buffer.get(), other.string_buffer.get(), other.string_buffer_length);
        std::memcpy(offsets_array.get(), other.offsets_array.get(), num_offsets * sizeof(u32));
        string_buffer_length = other.string_buffer_length;
        array_size = other.array_size;
    }
}

Strings::Strings(Strings&& other) noexcept: Strings{}
{
    swap(other);
}

Strings& Strings::operator=(const Strings& other)
{
    Strings copy{other};
    swap(copy);
    return *this;
}

Strings& Strings::operator=(Strings&& other) noexcept
{
    Strings moved{move(other)};
    swap(moved);
    return *this;
}

Strings::~Strings() noexcept = default;

void Strings::swap(Strings& other) noexcept
{
    floormat::swap(string_buffer, other.string_buffer);
    floormat::swap(offsets_array, other.offsets_array);
    floormat::swap(string_buffer_length, other.string_buffer_length);
    floormat::swap(array_size, other.array_size);
}

[[fm_always_inline]] u32 Strings::array_capacity() const noexcept
{
    const usize num_offsets = offsets_array.size();
    return (u32)(num_offsets - (num_offsets > 0));
}

[[fm_always_inline]] StringView Strings::at(u32 index) const
{
    fm_debug3_assert(index < array_size);
    const u32 offset = offsets_array[index], size = offsets_array[index + 1] - offset - 1;
    return StringView{string_buffer.get() + offset, size, StringViewFlag::NullTerminated};
}

void Strings::reserve(u32 reserve_size)
{
    if (reserve_size > array_capacity())
    {
        HeapArray<u32[]> offsets{DefaultInit, usize{reserve_size} + 1};
        if (array_size > 0)
            std::memcpy(offsets.get(), offsets_array.get(), (usize{array_size} + 1) * sizeof(u32));
        offsets_array = move(offsets);
    }
}

u32 Strings::find_lower_bound(StringView s) const
{
    // lower_bound() passes references into offsets_array, so an element's address gives its index.
    const u32* offsets = offsets_array.get();
    auto is_less = [this, offsets](const u32& offset, StringView value) { return at((u32)(&offset - offsets)) < value; };
    return (u32)(lower_bound(offsets, offsets + array_size, s, is_less) - offsets);
}

u32 Strings::find_lower_bound(StringView s, u32 hint) const
{
    if (hint <= array_size && (hint == array_size || s <= at(hint)) && (hint == 0 || at(hint - 1) < s))
        return hint;
    else
        return find_lower_bound(s);
}

u32 Strings::find(StringView s) const
{
    const u32 index = find_lower_bound(s);
    if (index < array_size && at(index) == s)
        return index;
    else
        return array_size;
}

void Strings::insert(u32 index, StringView s)
{
    fm_assert(index <= array_size);
    fm_assert(array_size < (u32)-1 && s.size() < (usize)((u32)-1 - string_buffer_length));
    const auto size = (u32)s.size();
    const u32 offset = index < array_size ? offsets_array[index] : string_buffer_length;
    const u32 added = size + 1, length = string_buffer_length + added;

    if (length > string_buffer.size())
    {
        const u32 capacity = new_capacity((u32)string_buffer.size(), length, min_string_buffer_capacity);
        HeapArray<char[]> buffer{DefaultInit, capacity};
        if (string_buffer_length > 0)
        {
            std::memcpy(buffer.get(), string_buffer.get(), offset);
            std::memcpy(buffer.get() + offset + added, string_buffer.get() + offset, string_buffer_length - offset);
        }
        if (size > 0)
            std::memcpy(buffer.get() + offset, s.data(), size);
        string_buffer = move(buffer);
    }
    else
    {
        // The shift leaves the added bytes at offset unchanged, so a key starting before offset is still at s.
        const uptr s_offset = (uptr)s.data() - (uptr)string_buffer.get();
        if (s_offset >= offset && s_offset < string_buffer_length)
            s = {s.data() + added, size};
        std::memmove(string_buffer.get() + offset + added, string_buffer.get() + offset,
                     string_buffer_length - offset);
        if (size > 0)
            std::memmove(string_buffer.get() + offset, s.data(), size);
    }
    string_buffer[offset + size] = '\0';
    string_buffer_length = length;

    if (array_size == array_capacity())
        reserve(new_capacity(array_capacity(), array_size + 1, min_array_capacity));
    for (u32 i = array_size; i > index; i--)
        offsets_array[i] = offsets_array[i - 1] + added;
    offsets_array[index] = offset;
    array_size++;
    offsets_array[array_size] = string_buffer_length;
}

void Strings::remove(u32 first, u32 last)
{
    fm_assert(first < last && last <= array_size);
    const u32 offset = offsets_array[first];
    const u32 removed = offsets_array[last] - offset;
    std::memmove(string_buffer.get() + offset, string_buffer.get() + offset + removed,
                 string_buffer_length - offset - removed);
    string_buffer_length -= removed;
    for (u32 i = first, j = last; j <= array_size; i++, j++)
        offsets_array[i] = offsets_array[j] - removed;
    array_size -= last - first;
}

} // namespace floormat::detail::sorted_string_map
