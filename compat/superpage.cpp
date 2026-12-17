#include "superpage.hpp"
#include "assert.hpp"
#include "atomic.hpp"
#include "strerror.hpp"
#include <cr/StringView.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "format.inl"
#include <windows.h>
#else
#include <cerrno>
#include <unistd.h>
#include <sys/mman.h>
#  ifdef __linux__
#    include <array>
#    include <cstdlib>
#    include <cstring>
#    include <fcntl.h>
#  endif
#  ifdef __FreeBSD__
#    include <fcntl.h>
#  endif
#  ifdef __APPLE__
#    include <mach/mach.h>
#    include <mach/mach_vm.h>
#    include <mach/vm_statistics.h>
#  endif
#endif

#if !defined MAP_ANONYMOUS && defined MAP_ANON
#define MAP_ANONYMOUS MAP_ANON
#endif

namespace floormat {

namespace {

// Circuit breaker: after the first failure, skip the large-page path entirely.
// SeLockMemoryPrivilege missing, hugepage pool empty, etc. don't change mid-run.
volatile u8 large_failed = 0;

[[maybe_unused]] constexpr usize LARGE_PAGE_FALLBACK = 2u << 20;   // 2 MiB - typical x86_64 large page
[[maybe_unused]] constexpr usize SMALL_PAGE_FALLBACK = 4u << 10;   // 4 KiB - last-resort rounding

inline usize round_up(usize bytes, usize page) noexcept
{
    return (bytes + page - 1) & ~(page - 1);
}

[[maybe_unused]] void warn_small_pages(const char* what, StringView why) noexcept
{
    fm_warn_once("superpage alloc failed, using small pages (%s): %s", what, why.data());
}

#if defined __FreeBSD__ && defined SHM_LARGEPAGE_ALLOC_DEFAULT
int freebsd_psind_2m() noexcept
{
    static const int result = [] {
        usize sizes[8];
        int n = getpagesizes(sizes, 8);
        for (int i = 1; i < n; i++)
            if (sizes[i] == LARGE_PAGE_FALLBACK)
                return i;
        return 0;
    }();
    return result;
}
#endif

struct raw_alloc { void* ptr; usize size; bool used_large; };

raw_alloc alloc_impl(usize bytes) noexcept
{
    fm_assert(bytes > 0);

#ifdef _WIN32
    if (!atomic_load(&large_failed, memory_order::relaxed))
    {
        const char* what;
        DWORD err;
        SetLastError(ERROR_SUCCESS);
        if (const auto lp = windows_enable_large_pages(); lp.page > 0)
        {
            usize sz = round_up(bytes, lp.page);
            void* p = VirtualAlloc(nullptr, sz,
                                   MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES,
                                   PAGE_READWRITE);
            if (p)
                return { p, sz, true };
            what = "VirtualAlloc(MEM_LARGE_PAGES)";
            err = GetLastError();
        }
        else
        {
            what = lp.err ? "enable SeLockMemoryPrivilege" : "GetLargePageMinimum";
            err = lp.err;
        }
        char errbuf[128], whybuf[192];
        StringView why = "large pages not supported"_s;
        if (err)
        {
            snformat(whybuf, "{} (GetLastError 0x{:08x})", get_win32_error_string(errbuf, err), err);
            why = whybuf;
        }
        warn_small_pages(what, why);
        atomic_store(&large_failed, 1, memory_order::relaxed);
    }
    usize sz = round_up(bytes, SMALL_PAGE_FALLBACK);
    void* p = VirtualAlloc(nullptr, sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    fm_assert(p);
    return { p, sz, false };

#else
    usize page = (usize)sysconf(_SC_PAGESIZE);
    if (page == 0)
        page = SMALL_PAGE_FALLBACK;

    // MAP_HUGETLB needs Linux 2.6.32, MAP_HUGE_2MB 3.8 and MADV_HUGEPAGE 2.6.38.
#  if defined __linux__ && defined MAP_HUGETLB
    if (!atomic_load(&large_failed, memory_order::relaxed))
    {
        usize sz = round_up(bytes, LARGE_PAGE_FALLBACK);
        int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB;
#    ifdef MAP_HUGE_2MB
        flags |= MAP_HUGE_2MB;
#    endif
        void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, flags, -1, 0);
        if (p != MAP_FAILED)
            return { p, sz, true };
#    ifndef MADV_HUGEPAGE
        char errbuf[128];
        warn_small_pages("mmap(MAP_HUGETLB)", get_error_string(errbuf, errno));
#    endif
        atomic_store(&large_failed, 1, memory_order::relaxed);
    }
    usize sz = round_up(bytes, page);
    void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    fm_assert(p != MAP_FAILED);
#    ifdef MADV_HUGEPAGE
    if (madvise(p, sz, MADV_HUGEPAGE) != 0)
    {
        char errbuf[128];
        warn_small_pages("madvise(MADV_HUGEPAGE)", get_error_string(errbuf, errno));
    }
#    endif
    return { p, sz, false };

#  elif defined __FreeBSD__ && defined MAP_ALIGNED_SUPER
#    ifdef SHM_LARGEPAGE_ALLOC_DEFAULT
    if (!atomic_load(&large_failed, memory_order::relaxed))
    {
        if (int psind = freebsd_psind_2m(); psind > 0)
        {
            usize sz = round_up(bytes, LARGE_PAGE_FALLBACK);
            // HARD can defragment forever. NOWAIT fails as soon as memory is fragmented.
            int fd = shm_create_largepage(SHM_ANON, O_RDWR, psind, SHM_LARGEPAGE_ALLOC_DEFAULT, 0);
            if (fd >= 0)
            {
                void* p = MAP_FAILED;
                if (ftruncate(fd, (off_t)sz) == 0)
                    p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                close(fd);
                if (p != MAP_FAILED)
                    return { p, sz, true };
            }
        }
        atomic_store(&large_failed, 1, memory_order::relaxed);
    }
#    endif
    // MAP_ALIGNED_SUPER gets superpages only if a free 2 MiB block exists.
    usize sz = round_up(bytes, page);
    void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_ALIGNED_SUPER, -1, 0);
    if (p == MAP_FAILED)
    {
        char errbuf[128];
        warn_small_pages("mmap(MAP_ALIGNED_SUPER)", get_error_string(errbuf, errno));
        p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
    fm_assert(p != MAP_FAILED);
    return { p, sz, false };

#  elifdef __APPLE__
    // Intel macOS: VM_FLAGS_SUPERPAGE_SIZE_2MB is defined only on x86_64 SDKs
    // and some macOS releases require an entitlement; circuit-break on failure.
#    ifdef VM_FLAGS_SUPERPAGE_SIZE_2MB
    if (!atomic_load(&large_failed, memory_order::relaxed))
    {
        usize large_sz = round_up(bytes, LARGE_PAGE_FALLBACK);
        mach_vm_address_t addr = 0;
        kern_return_t kr = mach_vm_allocate(
            mach_task_self(), &addr, large_sz,
            VM_FLAGS_ANYWHERE | VM_FLAGS_SUPERPAGE_SIZE_2MB);
        if (kr == KERN_SUCCESS)
            return { reinterpret_cast<void*>(addr), large_sz, true };
        warn_small_pages("mach_vm_allocate", mach_error_string(kr));
        atomic_store(&large_failed, 1, memory_order::relaxed);
    }
#    endif
    usize sz = round_up(bytes, page);
    void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    fm_assert(p != MAP_FAILED);
    return { p, sz, false };

#  else
    // generic POSIX: plain anonymous mmap, zero-page-backed on demand.
    usize sz = round_up(bytes, page);
    void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    fm_assert(p != MAP_FAILED);
    return { p, sz, false };
#  endif
#endif
}

} // namespace

#ifdef _WIN32
large_pages windows_enable_large_pages() noexcept
{
    static const large_pages result = []() -> large_pages {
        usize page = GetLargePageMinimum();
        if (page == 0)
            return {};
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(),
                              TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok))
            return { 0, (u32)GetLastError() };
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        BOOL ok = LookupPrivilegeValueA(nullptr, "SeLockMemoryPrivilege",
                                        &tp.Privileges[0].Luid);
        if (ok)
            ok = AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        DWORD err = GetLastError();
        CloseHandle(tok);
        if (!ok || err == ERROR_NOT_ALL_ASSIGNED)
            return { 0, (u32)err };
        return { page, 0 };
    }();
    return result;
}
#endif

#ifdef __linux__
namespace {

// Returns the file's first 63 bytes, or an empty string when it can't be read.
std::array<char, 64> read_text_file(const char* path)
{
    std::array<char, 64> buf;
    buf[0] = '\0';
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0)
    {
        const auto n = read(fd, buf.data(), buf.size() - 1);
        close(fd);
        buf[n > 0 ? (size_t)n : 0] = '\0';
    }
    return buf;
}

} // namespace

superpage_mode linux_superpage_mode() noexcept
{
    static const superpage_mode result = [] {
        // hpage_pmd_size needs Linux 4.10.
        const auto pmd_size = read_text_file("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size");
        if (std::strtoull(pmd_size.data(), nullptr, 10) != 2u << 20)
            return superpage_mode::not_supported;
        else
        {
            // The per-size file overrides the top-level one unless it reads inherit. It needs Linux 6.8.
            auto enabled = read_text_file("/sys/kernel/mm/transparent_hugepage/hugepages-2048kB/enabled");
            if (!enabled[0] || std::strstr(enabled.data(), "[inherit]"))
                enabled = read_text_file("/sys/kernel/mm/transparent_hugepage/enabled");
            if (std::strstr(enabled.data(), "[always]"))
                return superpage_mode::always;
            else if (std::strstr(enabled.data(), "[madvise]"))
                return superpage_mode::madvise;
            else if (std::strstr(enabled.data(), "[never]"))
                return superpage_mode::never;
            else
                return superpage_mode::not_supported;
        }
    }();
    return result;
}
#endif

superpage_alloc_t superpage_alloc(usize bytes) noexcept
{
    const auto a = alloc_impl(bytes);
    fm_assert(a.size == (usize)(u32)a.size);
    return { a.ptr, (u32)a.size, a.used_large };
}

void superpage_free(superpage_alloc_t a) noexcept
{
    if (!a.ptr)
        return;
#ifdef _WIN32
    BOOL ok = VirtualFree(a.ptr, 0, MEM_RELEASE);
    fm_assert(ok);
#elif defined __APPLE__ && defined VM_FLAGS_SUPERPAGE_SIZE_2MB
    // macOS large path goes through mach_vm_allocate, plain path through mmap.
    bool ok;
    if (a.used_large)
        ok = mach_vm_deallocate(mach_task_self(), reinterpret_cast<mach_vm_address_t>(a.ptr), a.size) == KERN_SUCCESS;
    else
        ok = munmap(a.ptr, a.size) == 0;
    fm_assert(ok);
#else
    int r = munmap(a.ptr, a.size);
    fm_assert(r == 0);
#endif
}

} // namespace floormat
