#include "virtual-memory.hpp"
#include "array-size.hpp"
#include "assert.hpp"
#include "strerror.hpp"
#include <cr/ArrayView.h>
#include <cr/StringView.h>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <unistd.h>
#include <sys/mman.h>
#ifdef __linux__
#include <cstdio>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#if __has_include(<sys/pidfd.h>)
#include <sys/pidfd.h>
#endif
#elifdef __FreeBSD__
#include <sys/sysctl.h>
#endif
#if !defined MAP_ANONYMOUS && defined MAP_ANON
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#endif

namespace floormat {

namespace {

usize round_up(usize bytes, usize page)
{
    fm_assert(bytes <= (usize)-1 - (page - 1));
    return (bytes + page - 1) & ~(page - 1);
}

[[noreturn]] void abort_with_os_error(const char* what, usize bytes)
{
    char buf[128];
#ifdef _WIN32
    const auto err = (u32)GetLastError();
    fm_abort("virtual_memory: %s of %zu bytes failed: %s (GetLastError 0x%08x)",
             what, bytes, get_win32_error_string(buf, err).data(), (unsigned)err);
#else
    fm_abort("virtual_memory: %s of %zu bytes failed: %s", what, bytes, get_error_string(buf, errno).data());
#endif
}

#ifdef __linux__
bool is_overcommit_never()
{
    static const bool ret = [] {
        const int fd = open("/proc/sys/vm/overcommit_memory", O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return false;
        else
        {
            char mode = 0;
            const bool is_never = read(fd, &mode, 1) == 1 && mode == '2';
            close(fd);
            return is_never;
        }
    }();
    return ret;
}

// MADV_FREE needs Linux 4.5. Under TSan, guard pages need MAP_FIXED_NOREPLACE, from 4.17.
constexpr unsigned min_linux_version[] = {4, fm_TSAN ? 17u : 5u};

[[maybe_unused]] const bool is_linux_version_checked = [] {
    utsname name;
    unsigned major = 0, minor = 0;
    fm_assert(uname(&name) == 0 && std::sscanf(name.release, "%u.%u", &major, &minor) == 2);
    if (major < min_linux_version[0] || major == min_linux_version[0] && minor < min_linux_version[1])
        fm_abort("Linux %u.%u is older than the %u.%u floormat needs", major, minor,
                 min_linux_version[0], min_linux_version[1]);
    return true;
}();

#if defined SYS_process_madvise && defined PIDFD_SELF
// process_madvise() takes any advice for the calling process from Linux 6.13, and PIDFD_SELF from 6.15.
bool is_process_madvise_on_self_supported()
{
    static const bool ret = [] {
        const usize page = virtual_memory::page_size();
        void* const p = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            abort_with_os_error("map", page);
        iovec iov{p, page};
        const bool is_supported =
            syscall(SYS_process_madvise, PIDFD_SELF, &iov, (usize)1, MADV_FREE, 0u) == (long)page;
        if (munmap(p, page) != 0)
            abort_with_os_error("unmap", page);
        return is_supported;
    }();
    return ret;
}
#endif
#elifdef __FreeBSD__
// Bit 0 of vm.overcommit makes allocations fail once reserved swap exceeds swap_total.
bool is_swap_reservation_enforced()
{
    static const bool ret = [] {
        int overcommit = 0;
        usize size = sizeof overcommit;
        return sysctlbyname("vm.overcommit", &overcommit, &size, nullptr, 0) == 0 && (overcommit & 1);
    }();
    return ret;
}
#endif

} // namespace

char* virtual_memory::data() const { return _data; }
usize virtual_memory::size() const { return _size; }

usize virtual_memory::page_size()
{
    static const usize ret = [] {
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        return (usize)si.dwPageSize;
#else
        return (usize)sysconf(_SC_PAGESIZE);
#endif
    }();
    return ret;
}

virtual_memory::virtual_memory(char* data, usize bytes) noexcept: _data{data}, _size{bytes} {}

virtual_memory::~virtual_memory() noexcept { release(); }

virtual_memory::virtual_memory(virtual_memory&& other) noexcept:
    _data{std::exchange(other._data, nullptr)},
    _size{std::exchange(other._size, 0)}
{
}

virtual_memory& virtual_memory::operator=(virtual_memory&& other) noexcept
{
    if (this != &other)
    {
        release();
        _data = std::exchange(other._data, nullptr);
        _size = std::exchange(other._size, 0);
    }
    return *this;
}

void virtual_memory::release() noexcept
{
    if (!_data)
        return;
#ifdef _WIN32
    const bool ok = VirtualFree(_data, 0, MEM_RELEASE);
#else
    const bool ok = munmap(_data, _size) == 0;
#endif
    if (!ok)
        abort_with_os_error("release", _size);
    _data = nullptr;
    _size = 0;
}

void virtual_memory::reserve(usize bytes)
{
    fm_assert(bytes > 0);
    release();
    const auto size = round_up(bytes, page_size());
#ifdef _WIN32
    auto* p = VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p)
        abort_with_os_error("reserve", size);
#else
    auto* p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
        abort_with_os_error("reserve", size);
#endif
    _data = (char*)p;
    _size = size;
}

void virtual_memory::commit(usize offset, usize bytes)
{
    fm_assert(offset <= _size && bytes <= _size - offset);
    if (bytes == 0)
        return;
    const auto page = page_size();
    const auto start = offset & ~(page - 1), end = round_up(offset + bytes, page);
#ifdef _WIN32
    if (!VirtualAlloc(_data + start, end - start, MEM_COMMIT, PAGE_READWRITE))
        abort_with_os_error("commit", end - start);
#else
    if (mprotect(_data + start, end - start, PROT_READ | PROT_WRITE) != 0)
        abort_with_os_error("commit", end - start);
#endif
}

void virtual_memory::decommit(usize offset, usize bytes)
{
    const auto page = page_size();
    fm_assert(offset % page == 0 && bytes % page == 0);
    fm_assert(offset <= _size && bytes <= _size - offset);
    if (bytes == 0)
        return;
#ifdef _WIN32
    if (!VirtualFree(_data + offset, bytes, MEM_DECOMMIT))
        abort_with_os_error("decommit", bytes);
#elifdef __linux__
    // Only a new mapping returns the commit charge that overcommit mode 2 takes. It splits the mapping,
    // and vm.max_map_count limits the number of mappings.
    if (is_overcommit_never())
    {
        constexpr int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED;
        if (mmap(_data + offset, bytes, PROT_NONE, flags, -1, 0) == MAP_FAILED)
            abort_with_os_error("decommit", bytes);
    }
    else if (madvise(_data + offset, bytes, MADV_DONTNEED) != 0)
        abort_with_os_error("decommit", bytes);
#else
    // Outside Linux, MADV_DONTNEED needn't discard the pages.
    constexpr int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED;
    if (mmap(_data + offset, bytes, PROT_NONE, flags, -1, 0) == MAP_FAILED)
        abort_with_os_error("decommit", bytes);
#endif
}

void virtual_memory::decommit_lazily(usize offset, usize bytes)
{
    if (!is_lazy_decommit_supported())
        decommit(offset, bytes);
    else
    {
        const auto page = page_size();
        fm_assert(offset % page == 0 && bytes % page == 0);
        fm_assert(offset <= _size && bytes <= _size - offset);
#ifdef _WIN32
        if (bytes > 0 && !VirtualAlloc(_data + offset, bytes, MEM_RESET, PAGE_READWRITE))
            abort_with_os_error("lazy decommit", bytes);
#elif defined __linux__ || defined __FreeBSD__
        // MADV_FREE needs Linux 4.5. Before 4.12, on systems without swap it frees the pages at once.
        if (bytes > 0 && madvise(_data + offset, bytes, MADV_FREE) != 0)
            abort_with_os_error("lazy decommit", bytes);
#endif
    }
}

void virtual_memory::decommit_lazily(ArrayView<const page_range> ranges)
{
#if defined __linux__ && defined SYS_process_madvise && defined PIDFD_SELF
    if (ranges.size() > 1 && is_lazy_decommit_supported() && is_process_madvise_on_self_supported())
    {
        const auto page = page_size();
        // One process_madvise() call advises less than 2 GiB and returns a short count for longer ranges.
        constexpr usize max_bytes_per_call = usize{1} << 30;
        iovec iov[64];
        for (usize i = 0; i < ranges.size(); )
        {
            u32 num_iovecs = 0;
            usize bytes = 0;
            for (; num_iovecs < array_size(iov) && i < ranges.size(); i++)
            {
                const auto [offset, range_bytes] = ranges[i];
                fm_assert(offset % page == 0 && range_bytes % page == 0);
                fm_assert(offset <= _size && range_bytes <= _size - offset);
                if (range_bytes > max_bytes_per_call - bytes)
                    break;
                iov[num_iovecs++] = {_data + offset, range_bytes};
                bytes += range_bytes;
            }
            if (num_iovecs == 0)
            {
                decommit_lazily(ranges[i].offset, ranges[i].bytes);
                i++;
            }
            else if (syscall(SYS_process_madvise, PIDFD_SELF, iov, (usize)num_iovecs, MADV_FREE, 0u) !=
                     (long)bytes)
                abort_with_os_error("lazy decommit", bytes);
        }
    }
    else
#endif
    {
        for (const page_range& r : ranges)
            decommit_lazily(r.offset, r.bytes);
    }
}

bool virtual_memory::is_lazy_decommit_supported()
{
#ifdef _WIN32
    return true;
#elifdef __linux__
    // MADV_FREE keeps the commit charge that overcommit mode 2 takes.
    return !is_overcommit_never();
#elifdef __FreeBSD__
    // MADV_FREE keeps the mapping, which holds its swap reservation.
    return !is_swap_reservation_enforced();
#else
    return false;
#endif
}

bool virtual_memory::is_mapping_replaced_by_decommit()
{
#ifdef _WIN32
    return false;
#elifdef __linux__
    return is_overcommit_never();
#else
    return true;
#endif
}

char* virtual_memory::map_pages(usize bytes, usize alignment)
{
    fm_assert(bytes > 0 && alignment > 0 && (alignment & (alignment - 1)) == 0);
    const auto size = round_up(bytes, page_size());
#ifdef _WIN32
    static const usize granularity = [] {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        return (usize)si.dwAllocationGranularity;
    }();
    if (alignment <= granularity)
    {
        auto* p = (char*)VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p)
            abort_with_os_error("map", size);
        return p;
    }
    else
    {
        fm_assert(size <= (usize)-1 - alignment);
        // Another thread may take the range between VirtualFree and VirtualAlloc.
        for (u32 i = 0; i < 64; i++)
        {
            auto* const q = (char*)VirtualAlloc(nullptr, size + alignment, MEM_RESERVE, PAGE_NOACCESS);
            if (!q)
                abort_with_os_error("reserve", size + alignment);
            if (!VirtualFree(q, 0, MEM_RELEASE))
                abort_with_os_error("release", size + alignment);
            auto* const aligned = q + (alignment - (uptr)q % alignment) % alignment;
            if (auto* p = (char*)VirtualAlloc(aligned, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                return p;
        }
        abort_with_os_error("map", size);
    }
#else
    const auto page = page_size();
    const auto extra = alignment > page ? alignment - page : 0;
    fm_assert(size <= (usize)-1 - extra);
    auto* const q = (char*)mmap(nullptr, size + extra, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (q == MAP_FAILED)
        abort_with_os_error("map", size + extra);
    auto* const p = q + (alignment - (uptr)q % alignment) % alignment;
    if (p != q && munmap(q, (usize)(p - q)) != 0)
        abort_with_os_error("unmap", (usize)(p - q));
    if (q + extra != p && munmap(p + size, (usize)(q + extra - p)) != 0)
        abort_with_os_error("unmap", (usize)(q + extra - p));
    return p;
#endif
}

void virtual_memory::unmap_pages(char* p, usize bytes)
{
    const auto size = round_up(bytes, page_size());
#ifdef _WIN32
    const bool ok = VirtualFree(p, 0, MEM_RELEASE);
#else
    const bool ok = munmap(p, size) == 0;
#endif
    if (!ok)
        abort_with_os_error("unmap", size);
}

} // namespace floormat
