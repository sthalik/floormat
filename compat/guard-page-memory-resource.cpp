#include "guard-page-memory-resource.hpp"
#include "assert.hpp"
#include "strerror.hpp"
#include "virtual-memory.hpp"
#include "random/chacha.hpp"
#include <cr/StringView.h>
#include <bit>
#include <gtl/phmap.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sys/mman.h>
#if !defined MAP_ANONYMOUS && defined MAP_ANON
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif

namespace floormat {

namespace {

// On 64-bit Windows and x86-64 Linux, mappings end 1 TiB below the top of user space, where libraries go.
#ifdef _WIN64
constexpr uptr min_mapping_address = uptr{1} << 32, max_mapping_address = 0x7effffffffff;
#elif defined __x86_64__ && defined __LP64__ && fm_TSAN
// TSan's mmap() fails or ignores an address outside its application memory, which includes [4 KiB, 512 GiB).
constexpr uptr min_mapping_address = uptr{1} << 32, max_mapping_address = (uptr{1} << 39) - 1;
#elif defined __x86_64__ && defined __LP64__ && defined __FreeBSD__ && fm_ASAN
// ASan's shadow memory on x86-64 FreeBSD ends at 0x500000000000.
constexpr uptr min_mapping_address = 0x500000000000, max_mapping_address = 0x7effffffffff;
#elif defined __x86_64__ && defined __LP64__
// ASan's shadow memory on x86-64 Linux ends at 0x10007fff8000.
constexpr uptr min_mapping_address = 0x10007fff8000, max_mapping_address = 0x7effffffffff;
#elif defined __LP64__
// On AArch64 Linux, ASan's LowMem range is [0, 2^36).
constexpr uptr min_mapping_address = uptr{1} << 32, max_mapping_address = (uptr{1} << 36) - 1;
#else
constexpr uptr min_mapping_address = 0x10000000, max_mapping_address = 0x6fffffff;
#endif

// Each attempt is one mmap() or VirtualAlloc() call at a random address.
// Under ASan on Windows, one in eight addresses lies in ASan's reserved shadow memory.
constexpr u32 max_mapping_attempts = 64;

#ifdef _WIN32
constexpr usize allocation_granularity = 64 * 1024;
#elif defined MAP_FIXED_NOREPLACE
constexpr int fixed_noreplace_flags = MAP_FIXED_NOREPLACE;
#elif defined MAP_EXCL
constexpr int fixed_noreplace_flags = MAP_FIXED | MAP_EXCL;
#else
// The address is a hint. When its range is taken, mmap() returns another address.
constexpr int fixed_noreplace_flags = 0;
#endif

usize round_up(usize x, usize alignment) { return (x + alignment - 1) & ~(alignment - 1); }

struct mapping_layout
{
    mapping_layout(usize bytes, usize alignment);

    // The mapping's first read_write_bytes hold the buffer. The rest of its mapping_bytes is inaccessible.
    usize mapping_bytes, read_write_bytes, start_alignment, buffer_offset;
};

mapping_layout::mapping_layout(usize bytes, usize alignment)
{
    fm_assert(std::has_single_bit(alignment) && alignment <= guard_page_memory_resource::max_alignment);
    fm_assert(bytes <= max_mapping_address);
    const usize page = virtual_memory::page_size();
    const usize page_bytes = alignment > page ? alignment : page;
    bytes += !bytes;
    read_write_bytes = round_up(bytes, page_bytes);
    mapping_bytes = read_write_bytes + page;
#ifdef _WIN32
    start_alignment = page_bytes > allocation_granularity ? page_bytes : allocation_granularity;
#else
    start_alignment = page_bytes;
#endif
    buffer_offset = read_write_bytes - round_up(bytes, alignment);
}

[[noreturn]] void abort_with_os_error(const char* what, usize bytes)
{
    char buf[128];
#ifdef _WIN32
    const auto err = (u32)GetLastError();
    fm_abort("guard_page_memory_resource: %s of %zu bytes failed: %s (GetLastError 0x%08x)",
             what, bytes, get_win32_error_string(buf, err).data(), (unsigned)err);
#else
#ifdef __linux__
    if (errno == ENOMEM)
        fm_abort("guard_page_memory_resource: %s of %zu bytes failed with ENOMEM. Each buffer takes two mappings, "
                 "and vm.max_map_count limits their number", what, bytes);
#endif
    fm_abort("guard_page_memory_resource: %s of %zu bytes failed: %s",
             what, bytes, get_error_string(buf, errno).data());
#endif
}

uptr random_address_for_mapping(const mapping_layout& L, u64 random_value)
{
    const uptr first = round_up(min_mapping_address, L.start_alignment);
    if (L.mapping_bytes > max_mapping_address - first) [[unlikely]]
        fm_abort("guard_page_memory_resource: %zu bytes don't fit below %p", L.mapping_bytes,
                 (void*)max_mapping_address);
    const uptr num_addresses = (max_mapping_address + 1 - L.mapping_bytes - first) / L.start_alignment + 1;
    return first + (uptr)(random_value % num_addresses) * L.start_alignment;
}

#ifdef _WIN32
// Returns nullptr when the range at addr is taken. A null addr lets the OS pick the address.
char* reserve_and_commit(void* addr, const mapping_layout& L)
{
    auto* const p = static_cast<char*>(VirtualAlloc(addr, L.mapping_bytes, MEM_RESERVE, PAGE_NOACCESS));
    if (!p)
    {
        if (addr && GetLastError() == ERROR_INVALID_ADDRESS)
            return nullptr;
        else
            abort_with_os_error("reserve", L.mapping_bytes);
    }
    else
    {
        fm_assert(!addr || p == addr);
        if (!VirtualAlloc(p, L.read_write_bytes, MEM_COMMIT, PAGE_READWRITE))
            abort_with_os_error("commit", L.read_write_bytes);
        return p;
    }
}
#else
void make_guard_page_inaccessible(char* start, const mapping_layout& L)
{
    if (mprotect(start + L.read_write_bytes, L.mapping_bytes - L.read_write_bytes, PROT_NONE) != 0)
        abort_with_os_error("mprotect", L.mapping_bytes - L.read_write_bytes);
}
#endif

template<typename F> char* map_at_random_address(const mapping_layout& L, F&& next_random_value)
{
    for (u32 i = 0; i < max_mapping_attempts; i++)
    {
        void* const addr = (void*)random_address_for_mapping(L, next_random_value());
#ifdef _WIN32
        if (char* const p = reserve_and_commit(addr, L))
            return p;
#else
        void* const p = mmap(addr, L.mapping_bytes, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | fixed_noreplace_flags, -1, 0);
        if (p == addr)
        {
            make_guard_page_inaccessible(static_cast<char*>(p), L);
            return static_cast<char*>(p);
        }
        else if (p != MAP_FAILED)
        {
            const int ret = munmap(p, L.mapping_bytes);
            fm_assert(ret == 0);
        }
#if !defined MAP_FIXED_NOREPLACE && defined MAP_EXCL
        // FreeBSD's MAP_EXCL fails with ENOMEM when the range is taken.
        else if (errno != EEXIST && errno != EINVAL && errno != ENOMEM)
#else
        else if (errno != EEXIST && errno != EINVAL)
#endif
            abort_with_os_error("mmap", L.mapping_bytes);
#endif
    }
    // On 32-bit the range can fill up. An address the OS picks may lie next to another mapping.
#ifdef _WIN32
    static_assert(guard_page_memory_resource::max_alignment <= allocation_granularity);
    return reserve_and_commit(nullptr, L);
#else
    char* const p = virtual_memory::map_pages(L.mapping_bytes, L.start_alignment);
    make_guard_page_inaccessible(p, L);
    return p;
#endif
}

struct buffer_layout { usize bytes, alignment; };

} // namespace

struct guard_page_memory_resource::impl
{
    gtl::flat_hash_map<uptr, buffer_layout> live_buffers;
    // Seeded from the OS, so addresses differ between processes.
    Random::ChaCha::csprng rng;
};

guard_page_memory_resource::~guard_page_memory_resource() noexcept
{
    fm_assert(!_impl || _impl->live_buffers.empty());
    delete _impl;
}

u32 guard_page_memory_resource::num_allocated_buffers() const noexcept
{
    _lock.lock();
    const u32 num = _impl ? (u32)_impl->live_buffers.size() : 0;
    _lock.unlock();
    return num;
}

void* guard_page_memory_resource::allocate(usize bytes, usize alignment) noexcept
{
    const mapping_layout L{bytes, alignment};
    char* const start = map_at_random_address(L, [this] {
        _lock.lock();
        if (!_impl)
            _impl = new impl;
        const u64 value = _impl->rng.next();
        _lock.unlock();
        return value;
    });
    char* const p = start + L.buffer_offset;
#if fm_ASAN
    __asan_poison_memory_region(start, L.read_write_bytes);
    __asan_unpoison_memory_region(p, bytes);
#endif
    _lock.lock();
    const bool is_inserted = _impl->live_buffers.try_emplace((uptr)p, buffer_layout{bytes, alignment}).second;
    _lock.unlock();
    fm_assert(is_inserted);
    return p;
}

void guard_page_memory_resource::deallocate(void* p, usize bytes, usize alignment) noexcept
{
    // A deallocated buffer's address may belong to another mapping by now, so only this map tells it apart.
    buffer_layout allocated{0, 0};
    _lock.lock();
    if (_impl)
    {
        if (const auto it = _impl->live_buffers.find((uptr)p); it != _impl->live_buffers.end())
        {
            allocated = it->second;
            _impl->live_buffers.erase(it);
        }
    }
    _lock.unlock();
    if (!allocated.alignment) [[unlikely]]
        fm_abort("guard_page_memory_resource: %p is no live buffer of this object", p);
    else if (allocated.bytes != bytes || allocated.alignment != alignment) [[unlikely]]
        fm_abort("guard_page_memory_resource: the buffer at %p has %zu bytes aligned to %zu, deallocated as %zu "
                 "aligned to %zu", p, allocated.bytes, allocated.alignment, bytes, alignment);
    const mapping_layout L{bytes, alignment};
    char* const start = static_cast<char*>(p) - L.buffer_offset;
#ifdef _WIN32
#if fm_ASAN
    // ASan on Windows doesn't intercept VirtualFree, so the pages would stay poisoned after their release.
    __asan_unpoison_memory_region(start, L.read_write_bytes);
#endif
    if (!VirtualFree(start, 0, MEM_RELEASE))
        abort_with_os_error("VirtualFree", L.mapping_bytes);
#else
    if (munmap(start, L.mapping_bytes) != 0)
        abort_with_os_error("munmap", L.mapping_bytes);
#endif
}

} // namespace floormat
