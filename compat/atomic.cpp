#include "atomic.hpp"
#include "defs.hpp"
#include <type_traits>
#ifdef FM_ATOMIC_RANDOM_DELAYS
#include "stl/chrono.hpp"
#include "stl/thread.hpp"
#endif

#if defined _MSC_VER && !defined __clang__
#define FM_ATOMIC_MSVC 1
#include <intrin.h>
#if !(defined _M_IX86 || defined _M_X64 || defined _M_ARM64)
#error "unsupported MSVC target"
#endif
#else
#define FM_ATOMIC_MSVC 0
#endif

#if defined __GNUC__ && !defined __clang__
// TSan doesn't model fences. borrowed-ptr-atomic.hpp avoids relying on one under TSan.
#pragma GCC diagnostic ignored "-Wtsan"
#endif

namespace floormat {

namespace {

#if !FM_ATOMIC_MSVC

// failure order of a compare-exchange can't be release or acq_rel
[[fm_always_inline]] constexpr int failure_order(memory_order o) noexcept
{
    using enum memory_order;
    return (int)(o == release ? relaxed : o == acq_rel ? acquire : o);
}

// i386 SysV only aligns 64-bit integers to 4 bytes. Tell the compiler the
// operand is naturally aligned so that it inlines cmpxchg8b instead of
// calling libatomic. Callers must keep 64-bit atomics 8-byte aligned.
typedef i64 aligned_int64_t __attribute__((aligned(8)));
typedef u64 aligned_uint64_t __attribute__((aligned(8)));
template<typename T> struct aligned_ { using type = T; };
template<> struct aligned_<i64> { using type = aligned_int64_t; };
template<> struct aligned_<u64> { using type = aligned_uint64_t; };
template<typename T> using A = aligned_<T>::type;

template<typename T> [[fm_always_inline]] inline volatile A<T>* al(volatile T* p) noexcept { return (volatile A<T>*)p; }
template<typename T> [[fm_always_inline]] inline const volatile A<T>* al(const volatile T* p) noexcept { return (const volatile A<T>*)p; }

#else

#ifdef _M_ARM64
void hw_fence() noexcept { __dmb(_ARM64_BARRIER_ISH); }
#else
void compiler_barrier() noexcept
{
#pragma warning(push)
#pragma warning(disable : 4996) // _ReadWriteBarrier is deprecated
    _ReadWriteBarrier();
#pragma warning(pop)
}
#endif

// Unsuffixed Interlocked intrinsics are full barriers on every target.
template<usize N> struct ops;

template<> struct ops<1>
{
    using I = char;
    static I load(const volatile I* p) noexcept { return __iso_volatile_load8((const volatile __int8*)p); }
    static void store(volatile I* p, I x) noexcept { __iso_volatile_store8((volatile __int8*)p, x); }
    static I xchg(volatile I* p, I x) noexcept { return _InterlockedExchange8(p, x); }
    static I cas(volatile I* p, I x, I cmp) noexcept { return _InterlockedCompareExchange8(p, x, cmp); }
    static I add(volatile I* p, I x) noexcept { return _InterlockedExchangeAdd8(p, x); }
    static I and_(volatile I* p, I x) noexcept { return _InterlockedAnd8(p, x); }
    static I or_(volatile I* p, I x) noexcept { return _InterlockedOr8(p, x); }
    static I xor_(volatile I* p, I x) noexcept { return _InterlockedXor8(p, x); }
};

template<> struct ops<2>
{
    using I = short;
    static I load(const volatile I* p) noexcept { return __iso_volatile_load16(p); }
    static void store(volatile I* p, I x) noexcept { __iso_volatile_store16(p, x); }
    static I xchg(volatile I* p, I x) noexcept { return _InterlockedExchange16(p, x); }
    static I cas(volatile I* p, I x, I cmp) noexcept { return _InterlockedCompareExchange16(p, x, cmp); }
    static I add(volatile I* p, I x) noexcept { return _InterlockedExchangeAdd16(p, x); }
    static I and_(volatile I* p, I x) noexcept { return _InterlockedAnd16(p, x); }
    static I or_(volatile I* p, I x) noexcept { return _InterlockedOr16(p, x); }
    static I xor_(volatile I* p, I x) noexcept { return _InterlockedXor16(p, x); }
};

template<> struct ops<4>
{
    using I = long;
    static I load(const volatile I* p) noexcept { return __iso_volatile_load32((const volatile int*)p); }
    static void store(volatile I* p, I x) noexcept { __iso_volatile_store32((volatile int*)p, (int)x); }
    static I xchg(volatile I* p, I x) noexcept { return _InterlockedExchange(p, x); }
    static I cas(volatile I* p, I x, I cmp) noexcept { return _InterlockedCompareExchange(p, x, cmp); }
    static I add(volatile I* p, I x) noexcept { return _InterlockedExchangeAdd(p, x); }
    static I and_(volatile I* p, I x) noexcept { return _InterlockedAnd(p, x); }
    static I or_(volatile I* p, I x) noexcept { return _InterlockedOr(p, x); }
    static I xor_(volatile I* p, I x) noexcept { return _InterlockedXor(p, x); }
};

#ifdef _M_IX86
// x86-32 only has cmpxchg8b for 64-bit values, so build everything on top of it.
template<> struct ops<8>
{
    using I = __int64;
    static I cas(volatile I* p, I x, I cmp) noexcept { return _InterlockedCompareExchange64(p, x, cmp); }
    template<typename F> static I rmw(volatile I* p, F&& f) noexcept
    {
        I old = cas(p, 0, 0);
        for (;;)
        {
            I prev = cas(p, f(old), old);
            if (prev == old)
                return old;
            old = prev;
        }
    }
    // An aligned 8-byte x87 load is atomic (this is what GCC emits too).
    // cmpxchg8b would write to the line, and intrinsics get split into two
    // 32-bit loads by the optimizer.
    static I load(const volatile I* p) noexcept
    {
        I value;
        __asm {
            mov eax, p
            fild qword ptr [eax]
            fistp qword ptr [value]
        }
        return value;
    }
    static void store(volatile I* p, I x) noexcept { (void)xchg(p, x); }
    static I xchg(volatile I* p, I x) noexcept { return rmw(p, [x](I) { return x; }); }
    static I add(volatile I* p, I x) noexcept { return rmw(p, [x](I v) { return (I)((unsigned __int64)v + (unsigned __int64)x); }); }
    static I and_(volatile I* p, I x) noexcept { return rmw(p, [x](I v) { return v & x; }); }
    static I or_(volatile I* p, I x) noexcept { return rmw(p, [x](I v) { return v | x; }); }
    static I xor_(volatile I* p, I x) noexcept { return rmw(p, [x](I v) { return v ^ x; }); }
};
#else
template<> struct ops<8>
{
    using I = __int64;
    static I load(const volatile I* p) noexcept { return __iso_volatile_load64(p); }
    static void store(volatile I* p, I x) noexcept { __iso_volatile_store64(p, x); }
    static I xchg(volatile I* p, I x) noexcept { return _InterlockedExchange64(p, x); }
    static I cas(volatile I* p, I x, I cmp) noexcept { return _InterlockedCompareExchange64(p, x, cmp); }
    static I add(volatile I* p, I x) noexcept { return _InterlockedExchangeAdd64(p, x); }
    static I and_(volatile I* p, I x) noexcept { return _InterlockedAnd64(p, x); }
    static I or_(volatile I* p, I x) noexcept { return _InterlockedOr64(p, x); }
    static I xor_(volatile I* p, I x) noexcept { return _InterlockedXor64(p, x); }
};
#endif

template<typename T> using Ops = ops<sizeof(T)>;
template<typename T> using I = Ops<T>::I;

template<typename T> volatile I<T>* ptr(volatile T* p) noexcept { return reinterpret_cast<volatile I<T>*>(p); }
template<typename T> const volatile I<T>* ptr(const volatile T* p) noexcept { return reinterpret_cast<const volatile I<T>*>(p); }
template<typename T> I<T> to_int(T x) noexcept { return (I<T>)x; }

#endif

#ifdef FM_ATOMIC_RANDOM_DELAYS
void random_delay() noexcept
{
    constexpr u32 num_atomic_ops_per_delay = 64, max_cpu_relax_calls_per_delay = 64;
    thread_local u32 xorshift_state =
        ((u32)std::chrono::steady_clock::now().time_since_epoch().count() ^ (u32)(uptr)&xorshift_state) | 1;
    u32 x = xorshift_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    xorshift_state = x;
    if (x % num_atomic_ops_per_delay == 0)
    {
        x /= num_atomic_ops_per_delay;
        if (x % 2 == 0)
            std::this_thread::yield();
        else
            for (u32 i = x / 2 % max_cpu_relax_calls_per_delay + 1; i != 0; --i)
                cpu_relax();
    }
}
#else
[[fm_always_inline]] inline void random_delay() noexcept {}
#endif

} // namespace

template<atomic_type T> [[fm_always_inline]] T atomic_load(const volatile T* p, memory_order o) noexcept
{
    random_delay();
#if !FM_ATOMIC_MSVC
    return __atomic_load_n(al(p), (int)o);
#else
    T ret = (T)Ops<T>::load(ptr(p));
#ifdef _M_ARM64
    if (o != memory_order::relaxed)
        hw_fence();
#else
    (void)o;
    compiler_barrier();
#endif
    return ret;
#endif
}

template<atomic_type T> [[fm_always_inline]] void atomic_store(volatile T* p, std::type_identity_t<T> x, memory_order o) noexcept
{
    random_delay();
#if !FM_ATOMIC_MSVC
    __atomic_store_n(al(p), x, (int)o);
#else
    if (o == memory_order::seq_cst)
        (void)Ops<T>::xchg(ptr(p), to_int(x));
    else
    {
#ifdef _M_ARM64
        if (o != memory_order::relaxed)
            hw_fence();
#else
        compiler_barrier();
#endif
        Ops<T>::store(ptr(p), to_int(x));
    }
#endif
}

template<atomic_type T> [[fm_always_inline]] T atomic_exchange(volatile T* p, std::type_identity_t<T> x, memory_order o) noexcept
{
    random_delay();
#if !FM_ATOMIC_MSVC
    return __atomic_exchange_n(al(p), x, (int)o);
#else
    (void)o;
    return (T)Ops<T>::xchg(ptr(p), to_int(x));
#endif
}

template<atomic_type T> [[fm_always_inline]] bool atomic_compare_exchange(volatile T* p, T& expected, std::type_identity_t<T> desired, memory_order o, bool weak) noexcept
{
    random_delay();
#if !FM_ATOMIC_MSVC
    A<T> e = expected;
    bool ret = __atomic_compare_exchange_n(al(p), &e, desired, weak, (int)o, failure_order(o));
    expected = e;
    return ret;
#else
    (void)o; (void)weak;
    auto cmp = to_int(expected);
    auto old = Ops<T>::cas(ptr(p), to_int(desired), cmp);
    if (old == cmp)
        return true;
    expected = (T)old;
    return false;
#endif
}

template<atomic_type T> [[fm_always_inline]] bool atomic_compare_exchange_weak(volatile T* p, T& expected, std::type_identity_t<T> desired, memory_order o) noexcept
{
    return atomic_compare_exchange(p, expected, desired, o, true);
}

#if !FM_ATOMIC_MSVC
#define FM_ATOMIC_FETCH_OP(name, msvc_op, msvc_arg)                                                 \
    template<atomic_type T> requires std::integral<T> [[fm_always_inline]]                          \
    T atomic_fetch_##name(volatile T* p, std::type_identity_t<T> x, memory_order o) noexcept        \
    {                                                                                               \
        random_delay();                                                                             \
        return __atomic_fetch_##name(al(p), x, (int)o);                                             \
    }
#else
#define FM_ATOMIC_FETCH_OP(name, msvc_op, msvc_arg)                                                 \
    template<atomic_type T> requires std::integral<T> [[fm_always_inline]]                          \
    T atomic_fetch_##name(volatile T* p, std::type_identity_t<T> x, memory_order o) noexcept        \
    {                                                                                               \
        random_delay();                                                                             \
        (void)o;                                                                                    \
        return (T)Ops<T>::msvc_op(ptr(p), msvc_arg);                                                \
    }
#endif

FM_ATOMIC_FETCH_OP(add, add,  to_int(x))
FM_ATOMIC_FETCH_OP(sub, add,  to_int(T(std::make_unsigned_t<T>(0) - std::make_unsigned_t<T>(x))))
FM_ATOMIC_FETCH_OP(and, and_, to_int(x))
FM_ATOMIC_FETCH_OP(or,  or_,  to_int(x))
FM_ATOMIC_FETCH_OP(xor, xor_, to_int(x))

#undef FM_ATOMIC_FETCH_OP

[[fm_always_inline]] void atomic_thread_fence(memory_order o) noexcept
{
    random_delay();
#if !FM_ATOMIC_MSVC
    __atomic_thread_fence((int)o);
#else
    if (o == memory_order::relaxed)
        return;
#ifdef _M_ARM64
    hw_fence();
#else
    if (o == memory_order::seq_cst)
    {
        compiler_barrier();
        volatile long guard = 0;
        (void)_InterlockedOr(&guard, 0);
        compiler_barrier();
    }
    else
        compiler_barrier();
#endif
#endif
}

[[fm_always_inline]] void cpu_relax() noexcept
{
#if FM_ATOMIC_MSVC
#ifdef _M_ARM64
    __yield();
#else
    _mm_pause();
#endif
#elif defined __x86_64__ || defined __i386__
    __builtin_ia32_pause();
#elifdef __aarch64__
    asm volatile("yield");
#elifdef __riscv
    asm volatile("pause");
#elif defined __powerpc__ || defined __powerpc64__
    asm volatile("or 27,27,27");
#else
    asm volatile("" ::: "memory");
#endif
}

#define FM_ATOMIC_INSTANTIATE(T)                                                                            \
    template T atomic_load<T>(const volatile T*, memory_order) noexcept;                                    \
    template void atomic_store<T>(volatile T*, T, memory_order) noexcept;                                   \
    template T atomic_exchange<T>(volatile T*, T, memory_order) noexcept;                                   \
    template bool atomic_compare_exchange<T>(volatile T*, T&, T, memory_order, bool) noexcept;              \
    template bool atomic_compare_exchange_weak<T>(volatile T*, T&, T, memory_order) noexcept;               \
    template T atomic_fetch_add<T>(volatile T*, T, memory_order) noexcept;                                  \
    template T atomic_fetch_sub<T>(volatile T*, T, memory_order) noexcept;                                  \
    template T atomic_fetch_and<T>(volatile T*, T, memory_order) noexcept;                                  \
    template T atomic_fetch_or <T>(volatile T*, T, memory_order) noexcept;                                  \
    template T atomic_fetch_xor<T>(volatile T*, T, memory_order) noexcept;

FM_ATOMIC_INSTANTIATE(signed char)
FM_ATOMIC_INSTANTIATE(unsigned char)
FM_ATOMIC_INSTANTIATE(short)
FM_ATOMIC_INSTANTIATE(unsigned short)
FM_ATOMIC_INSTANTIATE(int)
FM_ATOMIC_INSTANTIATE(unsigned)
FM_ATOMIC_INSTANTIATE(long)
FM_ATOMIC_INSTANTIATE(unsigned long)
FM_ATOMIC_INSTANTIATE(long long)
FM_ATOMIC_INSTANTIATE(unsigned long long)

#undef FM_ATOMIC_INSTANTIATE

template void* atomic_load<void*>(void* const volatile*, memory_order) noexcept;
template void atomic_store<void*>(void* volatile*, void*, memory_order) noexcept;
template void* atomic_exchange<void*>(void* volatile*, void*, memory_order) noexcept;
template bool atomic_compare_exchange<void*>(void* volatile*, void*&, void*, memory_order, bool) noexcept;
template bool atomic_compare_exchange_weak<void*>(void* volatile*, void*&, void*, memory_order) noexcept;

} // namespace floormat
