#include "component-storage.hpp"
#include "compat/assert.hpp"
#include <utility>
#include <cr/GrowableArray.h>

namespace floormat {

bit_storage::bit_storage() noexcept = default;
bit_storage::~bit_storage() noexcept = default;

bit_storage::bit_storage(bit_storage&& other) noexcept:
    _bytes{move(other._bytes)},
    _size{std::exchange(other._size, 0)}
{
}

bit_storage& bit_storage::operator=(bit_storage&& other) noexcept
{
    std::swap(_bytes, other._bytes);
    std::swap(_size, other._size);
    return *this;
}

bool bit_storage::operator[](u32 i) const noexcept
{
    return view()[i];
}

void bit_storage::set(u32 i, bool value) noexcept
{
    view().set(i, value);
}

MutableBitArrayView bit_storage::view() noexcept
{
    return {_bytes.data(), 0, _size};
}

BitArrayView bit_storage::view() const noexcept
{
    return {_bytes.data(), 0, _size};
}

void bit_storage::reserve(u32 capacity)
{
    arrayReserve(_bytes, (usize{capacity} + 7) / 8);
}

void bit_storage::append()
{
    if (_size % 8 == 0)
        arrayAppend(_bytes, '\0');
    _size++;
}

void bit_storage::remove_unordered(u32 i)
{
    fm_assert(i < _size);
    const u32 last = _size - 1;
    const auto bits = view();
    bits.set(i, bits[last]);
    bits.reset(last);
    if (last % 8 == 0)
        arrayRemoveSuffix(_bytes);
    _size = last;
}

void bit_storage::move_value_to(bit_storage& dst, u32 i)
{
    const bool value = (*this)[i];
    dst.append();
    dst.set(dst._size - 1, value);
    remove_unordered(i);
}

void bit_storage::clear()
{
    arrayClear(_bytes);
    _size = 0;
}

} // namespace floormat
