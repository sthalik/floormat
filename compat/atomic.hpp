#pragma once
#include "integer-types.hpp"
#include "contains.hpp"
#include <concepts>
#include <type_traits>

namespace floormat {

#ifdef __ATOMIC_RELAXED
enum class memory_order : int {
    relaxed = __ATOMIC_RELAXED, acquire = __ATOMIC_ACQUIRE, release = __ATOMIC_RELEASE,
    acq_rel = __ATOMIC_ACQ_REL, seq_cst = __ATOMIC_SEQ_CST,
};
#else
// Copied from MSVC STL's _Atomic_memory_order_*, declared only in <atomic>. Checked by test/memory-order.cpp.
enum class memory_order : int { relaxed = 0, acquire = 2, release = 3, acq_rel = 4, seq_cst = 5, };
#endif

// The fixed-width aliases miss some types: on macOS, uptr and usize are unsigned long
// and u64 is unsigned long long.
template<typename T>
concept atomic_type = std::same_as<T, signed char> || std::same_as<T, unsigned char>      ||
                      std::same_as<T, short>       || std::same_as<T, unsigned short>     ||
                      std::same_as<T, int>         || std::same_as<T, unsigned>           ||
                      std::same_as<T, long>        || std::same_as<T, unsigned long>      ||
                      std::same_as<T, long long>   || std::same_as<T, unsigned long long> ||
                      std::same_as<T, void*>;

// 64-bit values must be 8-byte aligned, which i386 SysV doesn't do by default. Definitions are
// instantiated in atomic.cpp, so without LTO GCC treats every memory order as seq_cst.

template<atomic_type T> [[nodiscard]] T atomic_load(const volatile T* p, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_type T> void atomic_store(volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_type T> T atomic_exchange(volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;

// On failure, `expected` is updated to the current value.
template<atomic_type T> bool atomic_compare_exchange(volatile T* p, T& expected, std::type_identity_t<T> desired, memory_order o = memory_order::seq_cst, bool weak = false) noexcept;
template<atomic_type T> bool atomic_compare_exchange_weak(volatile T* p, T& expected, std::type_identity_t<T> desired, memory_order o = memory_order::seq_cst) noexcept;

// These call the void* versions. Clang and GCC let a void* access alias any pointer, which the standard doesn't.
template<typename T> requires (!std::is_void_v<T>)
[[nodiscard]] T* atomic_load(T* const volatile* p, memory_order o = memory_order::seq_cst) noexcept
{
    return static_cast<T*>(atomic_load(reinterpret_cast<void* const volatile*>(p), o));
}

template<typename T> requires (!std::is_void_v<T>)
T* atomic_exchange(T* volatile* p, std::type_identity_t<T>* x, memory_order o = memory_order::seq_cst) noexcept
{
    return static_cast<T*>(atomic_exchange(reinterpret_cast<void* volatile*>(p), x, o));
}

template<typename T> requires (!std::is_void_v<T>)
bool atomic_compare_exchange(T* volatile* p, T*& expected, std::type_identity_t<T>* desired, memory_order o = memory_order::seq_cst, bool weak = false) noexcept
{
    void* e = expected;
    bool ret = atomic_compare_exchange(reinterpret_cast<void* volatile*>(p), e, desired, o, weak);
    expected = static_cast<T*>(e);
    return ret;
}

template<atomic_type T> requires std::integral<T> T atomic_fetch_add(volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_type T> requires std::integral<T> T atomic_fetch_sub(volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_type T> requires std::integral<T> T atomic_fetch_and(volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_type T> requires std::integral<T> T atomic_fetch_or (volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_type T> requires std::integral<T> T atomic_fetch_xor(volatile T* p, std::type_identity_t<T> x, memory_order o = memory_order::seq_cst) noexcept;

void atomic_thread_fence(memory_order o = memory_order::seq_cst) noexcept;
void cpu_relax() noexcept;

#if defined __linux__ && !defined FM_NO_PLATFORM_ATOMIC_WAIT
constexpr inline u32 atomic_wait_sizes[] = { 4 };
#elif defined __FreeBSD__ && !defined FM_NO_PLATFORM_ATOMIC_WAIT && defined __LP64__
constexpr inline u32 atomic_wait_sizes[] = { 4, 8 };
#elif defined __FreeBSD__ && !defined FM_NO_PLATFORM_ATOMIC_WAIT
constexpr inline u32 atomic_wait_sizes[] = { 4 };
#elif defined __APPLE__ && !defined FM_NO_PLATFORM_ATOMIC_WAIT && defined __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ && __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ >= 140400
constexpr inline u32 atomic_wait_sizes[] = { 4, 8 };
#else
constexpr inline u32 atomic_wait_sizes[] = { 1, 2, 4, 8 };
#endif

consteval bool atomic_wait_size_supported(usize size)
{
    return contains(atomic_wait_sizes, size);
}

template<typename T>
concept atomic_wait_type = atomic_type<T> && std::integral<T> && atomic_wait_size_supported(sizeof(T));

template<atomic_wait_type T> void atomic_wait(const volatile T* p, std::type_identity_t<T> old, memory_order o = memory_order::seq_cst) noexcept;
template<atomic_wait_type T> void atomic_notify_one(const volatile T* p) noexcept;
template<atomic_wait_type T> void atomic_notify_all(const volatile T* p) noexcept;

} // namespace floormat
