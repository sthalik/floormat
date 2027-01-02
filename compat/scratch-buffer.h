#pragma once
#include "defs.hpp"
#include "is-one-of.hpp"
#include "range-access.hpp"
#include <concepts>
#include <type_traits>

namespace floormat::detail::ScratchBuffer {

constexpr inline usize memory_alignment = 64;

struct Buffer final
{
    void* data;
    Buffer* next;
    usize capacity; // in bytes

    // Returns the pool's first buffer, or a new one when the pool is empty.
    static Buffer* take_from_pool(usize min_bytes);
    void return_to_pool() noexcept;
    // Overwrites data without freeing the memory it pointed to, whose elements the caller still has to move.
    void allocate_memory(usize bytes);
    static void free_memory(void* memory) noexcept;
    // Makes ASan report accesses past the first new_bytes bytes. old_bytes is 0 for memory from take_from_pool()
    // and allocate_memory(), and new_bytes has to be 0 before return_to_pool().
    void annotate_contiguous_container(usize old_bytes, usize new_bytes) noexcept;
};

template<typename T> concept CharacterType = is_one_of<T, char, wchar_t, char8_t, char16_t, char32_t>;
template<CharacterType T> constexpr inline T null_character{};

} // namespace floormat::detail::ScratchBuffer

namespace floormat {

template<typename T>
class ScratchBuffer final
{
    static constexpr bool is_null_terminated = detail::ScratchBuffer::CharacterType<T>;

    T* _data = empty_data();
    u32 _size = 0, _capacity = 0;
    detail::ScratchBuffer::Buffer* _buffer = nullptr;

    static constexpr T* empty_data() noexcept;
    static usize size_in_bytes(usize n) noexcept;
    void set_size(u32 n) noexcept;
    void truncate(u32 n) noexcept;
    template<typename U> T& unchecked_push_back(U&& value);

public:
    constexpr ScratchBuffer() noexcept = default;
    ~ScratchBuffer() noexcept;
    fm_DISABLE_COPY(ScratchBuffer);
    ScratchBuffer(ScratchBuffer&& other) noexcept;
    ScratchBuffer& operator=(ScratchBuffer&& other) noexcept;
    void swap(ScratchBuffer& other) noexcept;

    T& push_back(const T& value);
    T& push_back(T&& value);
    // r must not point into this buffer, whose memory is freed when it grows.
    template<typename R> requires sized_range<R> void append_range(R&& r);
    void pop_back() noexcept;
    void clear() noexcept;
    void reserve(u32 n);
    void resize(u32 n);
    // The caller must construct the new elements with construct_at() unless T is trivially copyable.
    void resize(NoInitT, u32 n);

    // For character types, data()[size()] is always a null character.
    T* data() noexcept;
    const T* data() const noexcept;
    u32 size() const noexcept;
    u32 capacity() const noexcept;
    bool empty() const noexcept;

    T& operator[](u32 i) noexcept;
    const T& operator[](u32 i) const noexcept;
    T& back() noexcept;
    const T& back() const noexcept;
    T* begin() noexcept;
    const T* begin() const noexcept;
    T* end() noexcept;
    const T* end() const noexcept;

    // StringView{buf} would prefer an ArrayView<char> conversion, which has no NullTerminated flag.
    operator ArrayView<T>() noexcept requires (!std::same_as<T, char>);
    operator ArrayView<const T>() const noexcept requires (!std::same_as<T, char>);
    operator StringView() const noexcept requires std::same_as<T, char>;
};

template<typename T>
constexpr T* ScratchBuffer<T>::empty_data() noexcept
{
    if constexpr (is_null_terminated)
        return const_cast<T*>(&detail::ScratchBuffer::null_character<T>);
    else
        return nullptr;
}

} // namespace floormat
