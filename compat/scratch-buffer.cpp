#include "scratch-buffer.hpp"
#include "assert.hpp"
#include "spinlock.hpp"
#include <new>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif

namespace floormat::detail::ScratchBuffer {

class Pool final
{
    Buffer* _first = nullptr;
    usize _size = 0;
    Spinlock _lock;

public:
    usize size() const noexcept;
    Buffer* pop() noexcept;
    void push(Buffer* buffer) noexcept;
};

constinit static Pool g_pool;

usize Pool::size() const noexcept
{
    return _size;
}

Buffer* Pool::pop() noexcept
{
    Locker<Spinlock> _{_lock};
    Buffer* const buffer = _first;
    if (buffer)
    {
        _first = buffer->next;
        _size--;
    }
    return buffer;
}

void Pool::push(Buffer* buffer) noexcept
{
    Locker<Spinlock> _{_lock};
    buffer->next = _first;
    _first = buffer;
    _size++;
}

void Buffer::allocate_memory(usize bytes)
{
    fm_assert(bytes == (u32)bytes);
    data = ::operator new(bytes, std::align_val_t{memory_alignment});
    capacity = bytes;
}

void Buffer::free_memory(void* memory) noexcept
{
    ::operator delete(memory, std::align_val_t{memory_alignment});
}

Buffer* Buffer::take_from_pool(usize min_bytes)
{
    constexpr usize min_capacity = 4096;

    if (Buffer* const buffer = g_pool.pop())
    {
#if fm_ASAN
        __asan_unpoison_memory_region(buffer->data, buffer->capacity);
#endif
        if (buffer->capacity < min_bytes)
        {
            const usize twice_capacity = buffer->capacity * 2;
            free_memory(buffer->data);
            buffer->allocate_memory(min_bytes > twice_capacity ? min_bytes : twice_capacity);
        }
        return buffer;
    }
    else
    {
        Buffer* const new_buffer = new Buffer{};
        new_buffer->allocate_memory(min_bytes > min_capacity ? min_bytes : min_capacity);
        return new_buffer;
    }
}

void Buffer::annotate_contiguous_container([[maybe_unused]] usize old_bytes, [[maybe_unused]] usize new_bytes) noexcept
{
#if fm_ASAN
    const char* const first = static_cast<const char*>(data);
    __sanitizer_annotate_contiguous_container(first, first + capacity, first + old_bytes, first + new_bytes);
#endif
}

void Buffer::return_to_pool() noexcept
{
#if fm_ASAN
    __asan_poison_memory_region(data, capacity);
#endif
    g_pool.push(this);
}

} // namespace floormat::detail::ScratchBuffer
