#pragma once
#include "compat/borrowed-ptr-fwd.hpp"
#include "compat/defs.hpp"
#include <type_traits>
#include <cr/Containers.h>

namespace floormat {

template<typename S, typename Obj> class Script;

// True when copying a T's bytes moves it, if the old bytes are then forgotten without running the destructor.
template<typename T> constexpr inline bool is_trivially_relocatable = std::is_trivially_copyable_v<T>;
template<typename T, typename Policy> constexpr inline bool is_trivially_relocatable<basic_bptr<T, Policy>> = true;
template<> constexpr inline bool is_trivially_relocatable<String> = true;
template<typename S, typename Obj> constexpr inline bool is_trivially_relocatable<Script<S, Obj>> = true;

// Starts on a 64-byte boundary. Its owner keeps the size and capacity, which arrays of one length can share.
// The destructor only frees the memory, so the owner calls clear() first.
template<typename T>
class aligned_array final
{
    T* _data = nullptr;

    void move_last_to(u32 size, u32 i) noexcept;

public:
    static constexpr usize alignment = 64;
    static_assert(alignof(T) <= alignment);

    aligned_array() noexcept = default;
    ~aligned_array() noexcept;
    fm_DISABLE_COPY(aligned_array);
    aligned_array(aligned_array&& other) noexcept;
    aligned_array& operator=(aligned_array&& other) noexcept;

    T* data() noexcept;
    const T* data() const noexcept;

    // In each function, size is the number of values before the call.
    void reallocate(u32 size, u32 capacity);
    // Value-initializes the new value. There must be room for it.
    void append(u32 size);
    void reset_value(u32 i);
    // The last value moves to index i.
    void remove_unordered(u32 size, u32 i);
    // Appends value i to dst, then removes it here as remove_unordered() does.
    void move_value_to(aligned_array& dst, u32 dst_size, u32 size, u32 i);
    void clear(u32 size);
};

template<typename T>
T* aligned_array<T>::data() noexcept
{
    return _data;
}

template<typename T>
const T* aligned_array<T>::data() const noexcept
{
    return _data;
}

} // namespace floormat
