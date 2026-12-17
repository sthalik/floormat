#pragma once
#include "chase-lev-deque.hpp"
#include <cstring>

namespace floormat {

inline void chase_lev_no_hooks::after_array_load() noexcept {}

inline void* volatile& ChaseLevBufferPool::buffer::operator[](i64 i) noexcept
{
    return reinterpret_cast<void* volatile*>(this + 1)[i & mask];
}

inline ChaseLevBufferPool::~ChaseLevBufferPool() noexcept
{
    for (auto& head : _heads)
        for (auto* b = static_cast<buffer*>(head); b; )
        {
            auto* next = b->next;
            ::operator delete(b, std::align_val_t{alignof(buffer)});
            b = next;
        }
}

inline auto ChaseLevBufferPool::get(u32 log2_capacity) noexcept -> buffer*
{
    fm_assert(log2_capacity < max_log2_capacity);
    void* volatile* head = &_heads[log2_capacity];
    // Taking the whole list avoids ABA: a CAS from b to b->next could succeed after b was
    // taken and put back with another successor.
    auto* b = static_cast<buffer*>(atomic_exchange(head, nullptr, memory_order::acquire));
    if (!b)
    {
        const auto capacity = i64{1} << log2_capacity;
        void* p = ::operator new(sizeof(buffer) + (usize)capacity * sizeof(void*), std::align_val_t{alignof(buffer)});
        b = new (p) buffer{capacity - 1, nullptr};
        std::memset(b + 1, 0, (usize)capacity * sizeof(void*));
        return b;
    }
    if (b->next)
        push(head, b->next);
    // Pairs with the acquire slot load in steal(): a thief of b's previous deque that reads
    // anything the new owner writes into b also sees its own deque's newer _array.
    atomic_thread_fence(memory_order::release);
    return b;
}

inline void ChaseLevBufferPool::put(buffer* b) noexcept
{
    b->next = nullptr;
    push(&_heads[std::bit_width((u64)b->mask)], b);
}

inline void ChaseLevBufferPool::push(void* volatile* head, buffer* first) noexcept
{
    buffer* last = first;
    while (last->next)
        last = last->next;
    void* h = atomic_load(head, memory_order::relaxed);
    do
        last->next = static_cast<buffer*>(h);
    while (!atomic_compare_exchange_weak(head, h, first, memory_order::release));
}

template<typename T, typename Hooks>
auto ChaseLevDeque<T, Hooks>::grow(buffer* a, i64 t, i64 b) noexcept -> buffer*
{
    buffer* n = _pool.get((u32)std::bit_width((u64)a->mask) + 1);
    for (i64 i = t; i < b; ++i)
        atomic_store(&(*n)[i], atomic_load(&(*a)[i], memory_order::relaxed), memory_order::relaxed);
    // Release, unlike the paper's relaxed store: a thief that loads a reused n must see the
    // copy, not slots left by n's previous deque.
    atomic_store(&_array, n, memory_order::release);
    // Only after the store, since steal() takes an unchanged _array as proof that a isn't reused.
    _pool.put(a);
    return n;
}

template<typename T, typename Hooks>
void ChaseLevDeque<T, Hooks>::store_bottom(i64 b) noexcept
{
    atomic_store(&_bottom, b, fm_TSAN ? memory_order::release : memory_order::relaxed);
}

template<typename T, typename Hooks>
ChaseLevDeque<T, Hooks>::ChaseLevDeque(ChaseLevBufferPool& pool, u32 log2_capacity) noexcept :
    _array{pool.get(log2_capacity)},
    _pool{pool}
{
}

template<typename T, typename Hooks>
ChaseLevDeque<T, Hooks>::~ChaseLevDeque() noexcept
{
    _pool.put(static_cast<buffer*>(_array));
}

template<typename T, typename Hooks>
void ChaseLevDeque<T, Hooks>::push(T* x) noexcept
{
    fm_debug_assert(x);
    i64 b = atomic_load(&_bottom, memory_order::relaxed);
    i64 t = atomic_load(&_top, memory_order::acquire);
    auto* a = static_cast<buffer*>(atomic_load(&_array, memory_order::relaxed));
    if (b - t > a->mask) [[unlikely]]
        a = grow(a, t, b);
    atomic_store(&(*a)[b], x, memory_order::relaxed);
    if constexpr (!fm_TSAN)
        atomic_thread_fence(memory_order::release);
    store_bottom(b + 1);
}

template<typename T, typename Hooks>
T* ChaseLevDeque<T, Hooks>::take() noexcept
{
    i64 b = atomic_load(&_bottom, memory_order::relaxed) - 1;
    auto* a = static_cast<buffer*>(atomic_load(&_array, memory_order::relaxed));
    T* x = nullptr;
    i64 t;
    if constexpr (fm_TSAN)
    {
        atomic_store(&_bottom, b, memory_order::seq_cst);
        t = atomic_load(&_top, memory_order::seq_cst);
    }
    else
    {
        atomic_store(&_bottom, b, memory_order::relaxed);
        atomic_thread_fence(memory_order::seq_cst);
        t = atomic_load(&_top, memory_order::relaxed);
    }
    if (t <= b)
    {
        x = static_cast<T*>(atomic_load(&(*a)[b], memory_order::relaxed));
        if (t == b)
        {
            if (!atomic_compare_exchange(&_top, t, t + 1, memory_order::seq_cst))
                x = nullptr;
            store_bottom(b + 1);
        }
    }
    else
        store_bottom(b + 1);
    return x;
}

template<typename T, typename Hooks>
T* ChaseLevDeque<T, Hooks>::steal() noexcept
{
    i64 t, b;
    if constexpr (fm_TSAN)
    {
        t = atomic_load(&_top, memory_order::seq_cst);
        b = atomic_load(&_bottom, memory_order::seq_cst);
    }
    else
    {
        t = atomic_load(&_top, memory_order::acquire);
        atomic_thread_fence(memory_order::seq_cst);
        b = atomic_load(&_bottom, memory_order::acquire);
    }
    if (t >= b)
        return nullptr;

    auto* a = static_cast<buffer*>(atomic_load(&_array, memory_order::acquire));
    Hooks::after_array_load();
    // Read before the CAS: once top moves past t, push() may reuse the slot. Acquire keeps
    // the _array check below after this read.
    auto* x = static_cast<T*>(atomic_load(&(*a)[t], memory_order::acquire));
    // A newer _array means a may be back in the pool and refilled by another deque.
    if (atomic_load(&_array, memory_order::relaxed) != a)
        return nullptr;
    bool won = atomic_compare_exchange(&_top, t, t + 1, memory_order::seq_cst);
    return won ? x : nullptr;
}

template<typename T, typename Hooks>
bool ChaseLevDeque<T, Hooks>::empty() const noexcept
{
    i64 t = atomic_load(&_top, memory_order::relaxed);
    i64 b = atomic_load(&_bottom, memory_order::relaxed);
    return t >= b;
}

} // namespace floormat
