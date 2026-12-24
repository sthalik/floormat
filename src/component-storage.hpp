#pragma once
#include "script-enums.hpp"
#include "compat/borrowed-ptr-fwd.hpp"
#include "compat/defs.hpp"
#include <type_traits>
#include <cr/Array.h>
#include <cr/BitArrayView.h>

namespace floormat {

template<typename S, typename Obj> class Script;

// True when a T can be moved by copying its bytes and zeroing the old ones.
// The destructor still runs on the zeroed T, which must own nothing.
template<typename T> constexpr inline bool is_bitwise_movable = std::is_trivially_copyable_v<T>;
template<typename T, typename Policy> constexpr inline bool is_bitwise_movable<basic_bptr<T, Policy>> = true;
template<> constexpr inline bool is_bitwise_movable<String> = true;
template<typename S, typename Obj> constexpr inline bool is_bitwise_movable<Script<S, Obj>> = true;
static_assert((u8)script_lifecycle::no_init == 0);

template<typename T>
class array_storage final
{
    Array<T> _array;

public:
    using reference = T&;
    using const_reference = const T&;

    array_storage() noexcept = default;
    ~array_storage() noexcept = default;
    fm_DISABLE_COPY(array_storage);
    fm_DEFAULT_MOVE_(array_storage);

    T& operator[](u32 i) noexcept;
    const T& operator[](u32 i) const noexcept;
    void set(u32 i, T value) noexcept;
    ArrayView<T> view() noexcept;
    ArrayView<const T> view() const noexcept;

    u32 capacity() noexcept;
    void reserve(u32 capacity);
    void append();
    // The last value moves to index i.
    void remove_unordered(u32 i);
    // Appends value i to dst, then removes it here as remove_unordered() does.
    void move_value_to(array_storage& dst, u32 i);
    void clear();
};

// Eight neighboring values share a byte, so two threads can't write them at the same time.
class bit_storage final
{
    Array<char> _bytes; // bits past _size are zero
    u32 _size = 0;

public:
    using reference = bool;
    using const_reference = bool;

    bit_storage() noexcept;
    ~bit_storage() noexcept;
    fm_DISABLE_COPY(bit_storage);
    bit_storage(bit_storage&& other) noexcept;
    bit_storage& operator=(bit_storage&& other) noexcept;

    bool operator[](u32 i) const noexcept;
    void set(u32 i, bool value) noexcept;
    MutableBitArrayView view() noexcept;
    BitArrayView view() const noexcept;

    void reserve(u32 capacity);
    void append();
    void remove_unordered(u32 i);
    void move_value_to(bit_storage& dst, u32 i);
    void clear();
};

// What component_table keeps a field of type T in, when the field shares its array with no other field.
template<typename T> struct storage_type { using type = array_storage<T>; };
template<> struct storage_type<bool> { using type = bit_storage; };

template<typename T>
T& array_storage<T>::operator[](u32 i) noexcept
{
    return _array[i];
}

template<typename T>
const T& array_storage<T>::operator[](u32 i) const noexcept
{
    return _array[i];
}

template<typename T>
void array_storage<T>::set(u32 i, T value) noexcept
{
    _array[i] = move(value);
}

template<typename T>
ArrayView<T> array_storage<T>::view() noexcept
{
    return _array;
}

template<typename T>
ArrayView<const T> array_storage<T>::view() const noexcept
{
    return _array;
}

} // namespace floormat
