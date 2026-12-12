#pragma once

#ifdef _MSC_VER
#   define fm_FUNCTION_NAME __FUNCSIG__
#else
#   define fm_FUNCTION_NAME __PRETTY_FUNCTION__
#endif

#define fm_DEPRECATED_COPY(type)                                                \
    [[deprecated, maybe_unused]] type(const type&) noexcept = default;          \
    [[deprecated, maybe_unused]] type& operator=(const type&) noexcept = default

#define fm_DEFAULT_COPY(type)                                                   \
    [[maybe_unused]] constexpr type(const type&) noexcept = default;            \
    [[maybe_unused]] constexpr type& operator=(const type&) noexcept = default

#define fm_DEFAULT_COPY_(type)                                                  \
    [[maybe_unused]] type(const type&) noexcept = default;                      \
    [[maybe_unused]] type& operator=(const type&) noexcept = default

#define fm_DISABLE_COPY(type)                                                   \
    type(const type&) = delete;                                                 \
    type& operator=(const type&) = delete

#define fm_DISABLE_MOVE(type)                                                   \
    type(type&&) = delete;                                                      \
    type& operator=(type&&) = delete

#define fm_DEPRECATED_MOVE(type)                                                \
    [[deprecated, maybe_unused]] type(type&&) = default;                        \
    [[deprecated, maybe_unused]] type& operator=(type&&) = default

#define fm_DEFAULT_MOVE(type)                                                   \
    [[maybe_unused]] constexpr type(type&&) noexcept = default;                 \
    [[maybe_unused]] constexpr type& operator=(type&&) noexcept = default

#define fm_DEFAULT_MOVE_(type)                                                  \
    [[maybe_unused]] type(type&&) noexcept = default;                           \
    [[maybe_unused]] type& operator=(type&&) noexcept = default

#define fm_DEFAULT_MOVE_COPY(type)                                              \
    [[maybe_unused]] fm_DEFAULT_MOVE(type);                                     \
    [[maybe_unused]] fm_DEFAULT_COPY(type)

#define fm_DEFAULT_MOVE_COPY_(type)                                             \
    [[maybe_unused]] fm_DEFAULT_MOVE_(type);                                    \
    [[maybe_unused]] fm_DEFAULT_COPY_(type)

#define fm_DISABLE_MOVE_COPY(type)                                              \
    fm_DISABLE_COPY(type);                                                      \
    fm_DISABLE_MOVE(type)

#ifdef _MSC_VER
#   define fm_noinline msvc::noinline
#   define fm_always_inline msvc::forceinline
#else
#   define fm_noinline gnu::noinline
#   define fm_always_inline gnu::always_inline
#endif

#ifdef __GNUG__
#   define fm_flatten gnu::flatten
#else
#   define fm_flatten
#endif

#ifdef _MSC_VER
// standard version not supported in MSVC v14x ABI
// see https://devblogs.microsoft.com/cppblog/msvc-cpp20-and-the-std-cpp20-switch/
#define fm_no_unique_address msvc::no_unique_address
#else
#define fm_no_unique_address no_unique_address
#endif

#if __has_cpp_attribute(lifetimebound)
#define fm_lifetimebound lifetimebound
#elif __has_cpp_attribute(clang::lifetimebound)
#define fm_lifetimebound clang::lifetimebound
#elif __has_cpp_attribute(msvc::lifetimebound)
#define fm_lifetimebound msvc::lifetimebound
#else
#define fm_lifetimebound
#endif

#ifdef _MSVC_CONSTEXPR_ATTRIBUTE
#define fm_msvc_cx_placement_new msvc::constexpr
#else
#define fm_msvc_cx_placement_new
#endif

#ifdef _MSC_VER
#define fm_UNROLL_disable
#define fm_UNROLL _Pragma("loop(ivdep)")
#define fm_UNROLL_4 fm_UNROLL
#define fm_UNROLL_8 fm_UNROLL
#define fm_UNROLL_2 fm_UNROLL
#else
#ifndef __SIZEOF_POINTER__
#error "missing __SIZEOF_POINTER__"
#endif
#define fm_UNROLL_disable _Pragma("GCC unroll 1")
#define fm_UNROLL_4 _Pragma("GCC unroll 4")
#define fm_UNROLL_8 _Pragma("GCC unroll 8")
#if __SIZEOF_POINTER__ > 4
#define fm_UNROLL _Pragma("GCC unroll 8")
#else
#define fm_UNROLL _Pragma("GCC unroll 4")
#endif
#endif

#ifdef __SANITIZE_ADDRESS__
#define fm_ASAN 1
#elifdef __has_feature
#if __has_feature(address_sanitizer)
#define fm_ASAN 1
#endif
#endif
#ifndef fm_ASAN
#define fm_ASAN 0
#endif

// ASan includes LeakSanitizer but doesn't set __has_feature(leak_sanitizer).
#if fm_ASAN
#define fm_LSAN 1
#elifdef __has_feature
#if __has_feature(leak_sanitizer)
#define fm_LSAN 1
#endif
#endif
#ifndef fm_LSAN
#define fm_LSAN 0
#endif

#ifdef __SANITIZE_THREAD__
#define fm_TSAN 1
#elifdef __has_feature
#if __has_feature(thread_sanitizer)
#define fm_TSAN 1
#endif
#endif
#ifndef fm_TSAN
#define fm_TSAN 0
#endif

// Valgrind can't be detected at compile time, so a build for Memcheck defines this to 1.
#ifndef fm_VALGRIND
#define fm_VALGRIND 0
#endif

// bench/alloc-trace-shim sees no slab buffers, so a build that records traces with it defines this to 1.
#ifndef fm_ALLOC_TRACE_SHIM
#define fm_ALLOC_TRACE_SHIM 0
#endif

#ifndef fm_FILENAME_MAX
#define fm_FILENAME_MAX (260)
#endif
