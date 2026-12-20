#include "compat/heap-array.inl"
#include "compat/slab-allocator-std.hpp"
#include "slab-allocator-tests.hpp"
#include "compat/superpage.hpp"
#include "compat/virtual-memory.hpp"
#include "random/random.hpp"
#include <utility>
#include <cr/Array.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/mman.h>
#ifdef __linux__
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/prctl.h>
#endif
#endif

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

#ifdef _WIN32
DWORD memory_state(const void* p)
{
    MEMORY_BASIC_INFORMATION info;
    fm_assert(VirtualQuery(p, &info, sizeof info) == sizeof info);
    return info.State;
}

// slab::memory_resource uses superpages only with VirtualAlloc2, which Windows 10 has since version 1803.
bool has_VirtualAlloc2()
{
    const HMODULE dll = GetModuleHandleA("kernelbase.dll");
    return dll && GetProcAddress(dll, "VirtualAlloc2");
}

// Returns true when a large page backs the page holding p, which the caller has written.
bool is_large_page(const void* p)
{
    PSAPI_WORKING_SET_EX_INFORMATION info = {};
    info.VirtualAddress = const_cast<void*>(p);
    fm_assert(QueryWorkingSetEx(GetCurrentProcess(), &info, sizeof info));
    return info.VirtualAttributes.Valid && info.VirtualAttributes.LargePage;
}

// Small pages pass only after large pages ran out, which these three errors report.
void check_large_page_backing(const void* p)
{
    if (!is_large_page(p))
    {
        const u32 err = slab::detail::large_page_commit_error();
        fm_assert(!slab::detail::is_large_page_commit_enabled());
        fm_assert(err == ERROR_NOT_ENOUGH_MEMORY || err == ERROR_NO_SYSTEM_RESOURCES || err == ERROR_COMMITMENT_LIMIT);
    }
}
#endif

// Returns true when the page holding p, which the caller has written, is committed. Linux may keep decommitted
// pages accessible, so this tests whether the page is resident. Lazily decommitted ones stay resident.
bool is_page_committed(const void* p)
{
#ifdef _WIN32
    return memory_state(p) == MEM_COMMIT;
#else
    const usize page = virtual_memory::page_size();
#ifdef __linux__
    unsigned char residency;
#else
    char residency;
#endif
    fm_assert(mincore((void*)((uptr)p / page * page), page, &residency) == 0);
    return residency & 1;
#endif
}

struct tag_large_buffers;
struct tag_resource_objects;
struct tag_arena_base_alignment;
struct tag_bytes_until_superpages;
struct tag_commits_past_bytes_until_superpages;
struct tag_arena_without_huge_pages_below_bytes_until_superpages;
struct tag_small_reservation_filled_to_last_slab;
struct tag_superpages_without_lock_memory_privilege;
struct tag_guard_pages;
struct tag_arrays_above_largest_slab;
struct tag_pool_pointer_pages_committed_as_size_classes_get_used;
struct tag_pools_without_slabs_reserving_no_memory;

struct alignas(8192) large_aligned_object { char bytes[65536 + 8192]; };

void test_large_buffers()
{
    using R = slab::memory_resource<tag_large_buffers, with_arrays_mapped_above_largest_slab>;
    static_assert(R::size_class_index(65536 + 16, 1) == (u32)-1);
    static_assert(R::size_class_index(sizeof(large_aligned_object), 8192) == (u32)-1);
    R r;
    const usize page = virtual_memory::page_size();
    auto check_large_buffer = [&r, page](char* p, usize bytes, usize alignment) {
        fm_assert(r.num_allocated_large_buffers() == 1);
        fm_assert((uptr)p % alignment == 0 && (uptr)p % page == 0);
        p[0] = 73;
        p[bytes - 1] = 79;
        fm_assert(p[0] == 73 && p[bytes - 1] == 79);
#if fm_ASAN
        fm_assert(!is_poisoned(p) && !is_poisoned(p + bytes - 1));
        fm_assert(bytes % page == 0 || is_poisoned(p + bytes));
#endif
#ifdef _WIN32
        fm_assert(memory_state(p) == MEM_COMMIT && memory_state(p + bytes - 1) == MEM_COMMIT);
#endif
    };
    auto check_unmapped = [&r]([[maybe_unused]] const char* p) {
        fm_assert(r.num_allocated_large_buffers() == 0);
#ifdef _WIN32
        fm_assert(memory_state(p) == MEM_FREE);
#endif
    };

    const slab::allocator<test_object<65536 + 16>, R> a{&r};
    char* const p = allocate_bytes(a);
    check_large_buffer(p, 65536 + 16, 1);
    a.deallocate(p);
    check_unmapped(p);

    const slab::allocator<large_aligned_object, R> b{&r};
    char* const q = allocate_bytes(b);
    check_large_buffer(q, sizeof(large_aligned_object), 8192);
    b.deallocate(q);
    check_unmapped(q);

    slab::std_allocator<u64, R> c{&r};
    u64* const x = c.allocate(8200);
    check_large_buffer(reinterpret_cast<char*>(x), 8200 * sizeof(u64), alignof(u64));
    c.deallocate(x, 8200);
    check_unmapped(reinterpret_cast<char*>(x));

    slab::std_allocator<aligned_8_kib_object, R> d{&r};
    aligned_8_kib_object* const y = d.allocate(9);
    check_large_buffer(y->bytes, 9 * sizeof(aligned_8_kib_object), 8192);
    d.deallocate(y, 9);
    check_unmapped(reinterpret_cast<char*>(y));
    fm_assert(!r.arena().base);
}

void test_resource_objects()
{
    using R = slab::memory_resource<tag_resource_objects, without_guard_pages(single_threaded)>;
    auto is_inside = [](const void* p, const virtual_memory& m) { return (uptr)p - (uptr)m.data() < m.size(); };
    R r1;
    char* p[3];
    char* q;
    const char* pagemap;
    {
        R r2;
        for (u32 i = 0; i < 3; i++)
            p[i] = static_cast<char*>(r1.allocate<64, 8>());
        q = static_cast<char*>(r2.allocate<64, 8>());
        check_buffers(p, 64);
        const slab::detail::arena &a1 = r1.arena(), &a2 = r2.arena();
        fm_assert(!is_inside(a1.memory.data(), a2.memory) && !is_inside(a2.memory.data(), a1.memory));
        fm_assert(!is_inside(a1.pagemap_memory.data(), a2.pagemap_memory));
        fm_assert(!is_inside(a2.pagemap_memory.data(), a1.pagemap_memory));
        fm_assert((r1.num_allocated_buffers<64, 8>() == 3 && r2.num_allocated_buffers<64, 8>() == 1));
        r2.deallocate<64, 8>(q);
        fm_assert((r1.num_allocated_buffers<64, 8>() == 3 && r2.num_allocated_buffers<64, 8>() == 0));
#if fm_ASAN
        fm_assert(is_poisoned(q));
#endif
        pagemap = a2.pagemap_memory.data();
    }
#ifdef _WIN32
    fm_assert(memory_state(q) == MEM_FREE && memory_state(pagemap) == MEM_FREE);
    fm_assert(memory_state(p[0]) == MEM_COMMIT);
#endif
#if fm_ASAN
    fm_assert(!is_poisoned(q));
#endif
    for (u32 i = 0; i < 3; i++)
        r1.deallocate<64, 8>(p[i]);
    fm_assert((r1.num_allocated_buffers<64, 8>() == 0));
    (void)pagemap;
}

template<slab::tunables Tunables>
void test_arena_base_alignment()
{
    using R = slab::memory_resource<tag_arena_base_alignment, Tunables>;
    R r;
    const slab::allocator<test_object<16>, R> a{&r};
    const u32 n = 2 * (Tunables.max_slab_bytes / 16) + 1;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    char* const base = r.arena().base;
    fm_assert((uptr)(base + Tunables.bytes_until_superpages) % (2 << 20) == 0 && (uptr)base % (64 << 10) == 0);
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

template<slab::tunables Tunables>
void test_buffers_on_both_sides_of_bytes_until_superpages()
{
    using R = slab::memory_resource<tag_bytes_until_superpages, Tunables>;
    static_assert(R::template pool_constants<6000, 16>.slab_bytes == 60000);
    constexpr u32 superpage_bytes = 2 << 20, bytes = 6000, slab_bytes = 60000;
    constexpr u32 boundary = Tunables.bytes_until_superpages == slab::tunables::no_superpages
                             ? 1 << 20 : Tunables.bytes_until_superpages;
    constexpr u32 n = (boundary + 2 * superpage_bytes) / slab_bytes * 10 + 20;
    R r;
    const slab::allocator<test_object<bytes>, R> a{&r};
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], bytes, i);
    }
    const slab::detail::arena& arena = r.arena();
    bool has_buffers_below_boundary = false, has_buffers_above_boundary = false;
    for (char* x : p)
    {
        has_buffers_below_boundary |= (uptr)x < (uptr)arena.base + boundary;
        has_buffers_above_boundary |= (uptr)x + bytes > (uptr)arena.base + boundary;
    }
    fm_assert(has_buffers_below_boundary && has_buffers_above_boundary);
    for (u32 i = 0; i < n; i++)
        fm_assert(has_pattern(p[i], bytes, i));
    if (arena.bytes_until_superpages != slab::tunables::no_superpages)
        fm_assert(arena.num_committed_superpages == 3);
#ifdef _WIN32
    for (u32 i = 0; i < arena.num_committed_superpages; i++)
    {
        const char* const superpage = arena.base + boundary + (usize)i * superpage_bytes;
        fm_assert(memory_state(superpage) == MEM_COMMIT);
        fm_assert(memory_state(superpage + superpage_bytes - 1) == MEM_COMMIT);
    }
#endif
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
void test_commits_past_bytes_until_superpages()
{
    using R = slab::memory_resource<tag_commits_past_bytes_until_superpages, Tunables>;
    constexpr u32 bytes = 65536, n = (1 << 20) / bytes + 1;
#ifdef _WIN32
    // A failed MEM_LARGE_PAGES commit in an earlier test would make this arena skip superpages.
    slab::detail::reenable_large_pages();
#endif
    R r;
    const slab::allocator<test_object<bytes>, R> a{&r};
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    const slab::detail::arena& arena = r.arena();
    const bool has_superpages = arena.bytes_until_superpages != slab::tunables::no_superpages;
    if constexpr (Tunables.bytes_until_superpages == slab::tunables::no_superpages)
        fm_assert(!has_superpages && arena.num_committed_superpages == 0);
    else
        fm_assert(arena.num_committed_superpages == (has_superpages ? 1u : 0u));
#ifdef _WIN32
    char* const past = arena.base + (1 << 20);
    constexpr u32 superpage_bytes = 2 << 20;
    if constexpr (Tunables.bytes_until_superpages != slab::tunables::no_superpages)
        fm_assert(has_superpages == (sizeof(void*) == 8 && windows_enable_large_pages().page == superpage_bytes &&
                                     has_VirtualAlloc2()));
    fm_assert(memory_state(past) == MEM_COMMIT && memory_state(past + bytes - 1) == MEM_COMMIT);
    const DWORD expected_state = has_superpages ? MEM_COMMIT : MEM_RESERVE;
    fm_assert(memory_state(past + bytes) == expected_state);
    fm_assert(memory_state(past + superpage_bytes - 1) == expected_state);
    fm_assert(memory_state(past + superpage_bytes) != MEM_COMMIT);
#endif
    write_pattern(p[n - 1], bytes, 1);
    fm_assert(has_pattern(p[n - 1], bytes, 1));
#ifdef _WIN32
    if (has_superpages)
        check_large_page_backing(p[n - 1]);
#endif
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0);
}

#ifdef __linux__
struct smaps_fields
{
    bool has_nh_flag = false, has_hg_flag = false;
    u64 anon_huge_pages_kib = 0;
};

smaps_fields read_smaps_fields(const void* p)
{
    const auto address = (unsigned long)p;
    std::FILE* const f = std::fopen("/proc/self/smaps", "r");
    fm_assert(f);
    char line[4096];
    bool is_holding_address = false, is_address_mapped = false;
    unsigned long start = 0, end = 0, kib = 0;
    smaps_fields ret;
    while (std::fgets(line, sizeof line, f))
    {
        if (std::sscanf(line, "%lx-%lx", &start, &end) == 2)
        {
            is_holding_address = start <= address && address < end;
            is_address_mapped |= is_holding_address;
        }
        else if (is_holding_address && std::sscanf(line, "AnonHugePages: %lu kB", &kib) == 1)
            ret.anon_huge_pages_kib = kib;
        else if (is_holding_address && std::strncmp(line, "VmFlags:", 8) == 0)
        {
            ret.has_nh_flag = std::strstr(line, " nh") != nullptr;
            ret.has_hg_flag = std::strstr(line, " hg") != nullptr;
        }
    }
    std::fclose(f);
    fm_assert(is_address_mapped);
    return ret;
}

// qemu-user fails MADV_NOHUGEPAGE, and its emulated /proc/self/smaps never shows nh.
bool is_nh_flag_shown_in_smaps()
{
    void* const p = mmap(nullptr, 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    fm_assert(p != MAP_FAILED);
    const bool ret = madvise(p, 1, MADV_NOHUGEPAGE) == 0 && read_smaps_fields(p).has_nh_flag;
    munmap(p, 1);
    return ret;
}

template<slab::tunables Tunables>
void test_arena_without_huge_pages_below_bytes_until_superpages()
{
    if (!is_nh_flag_shown_in_smaps())
        return;
    using R = slab::memory_resource<tag_arena_without_huge_pages_below_bytes_until_superpages, Tunables>;
    constexpr u32 bytes = 65536, n = (4 << 20) / bytes;
    R r;
    const slab::allocator<test_object<bytes>, R> a{&r};
    char* p[n];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    for (u32 i = 0; i < n; i++)
        write_pattern(p[i], bytes, i);
    const slab::detail::arena& arena = r.arena();
    const smaps_fields fields = read_smaps_fields(arena.base);
    fm_assert(fields.has_nh_flag);
    fm_assert(fields.anon_huge_pages_kib == 0);
    if (arena.bytes_until_superpages != slab::tunables::no_superpages)
    {
        const smaps_fields superpage_fields = read_smaps_fields(arena.base + arena.bytes_until_superpages);
        fm_assert(!superpage_fields.has_nh_flag);
        fm_assert(superpage_fields.has_hg_flag == (linux_superpage_mode() == superpage_mode::madvise));
    }
    for (u32 i = 0; i < n; i++)
        fm_assert(has_pattern(p[i], bytes, i));
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0);
}
#endif

constexpr slab::tunables small_reservation_tunables{.arena_reservation_bytes = 4 << 20,
                                                   .max_first_slab_bytes = 64 << 10,
                                                   .max_array_extent_bytes = 2 << 20,
                                                   .bytes_until_superpages = 1984 << 10,
                                                   .buffer_source = slab::buffer_source::slabs};
static_assert(((4 << 20) - small_reservation_tunables.bytes_until_superpages) % (2 << 20) != 0);

void test_small_reservation_filled_to_last_slab()
{
    using R = slab::memory_resource<tag_small_reservation_filled_to_last_slab, small_reservation_tunables>;
    constexpr u32 num_resources = 4, n = (4 << 20) / sizeof(u32_array<4>);
    R r[num_resources];
    Array<u32_array<4>*> buffers{NoInit, (usize)n * num_resources};
    for (u32 k = 0; k < num_resources; k++)
    {
        const slab::allocator<u32_array<4>, R> a{&r[k]};
        for (u32 i = 0; i < n; i++)
        {
            auto* const q = static_cast<u32_array<4>*>(a.allocate());
            buffers[(usize)k * n + i] = q;
            *q = {{i, k, ~i, ~k}};
        }
        const slab::detail::arena& arena = r[k].arena();
        fm_assert(arena.bump_offset == arena.max_bump_offset);
        if (arena.bytes_until_superpages != slab::tunables::no_superpages)
            fm_assert(arena.num_committed_superpages == 2);
#ifdef _WIN32
        fm_assert(memory_state(arena.base + (4 << 20) - 1) == MEM_COMMIT);
#endif
    }
    for (u32 k = 0; k < num_resources; k++)
    {
        const slab::allocator<u32_array<4>, R> a{&r[k]};
        for (u32 i = 0; i < n; i++)
        {
            auto* const q = buffers[(usize)k * n + i];
            fm_assert(q->values[0] == i && q->values[1] == k && q->values[2] == ~i && q->values[3] == ~k);
            a.deallocate(q);
        }
        fm_assert(a.num_allocated_buffers() == 0);
    }
}

#ifdef _WIN32
bool set_lock_memory_privilege(bool is_enabled)
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = is_enabled ? SE_PRIVILEGE_ENABLED : 0;
    const bool ok = LookupPrivilegeValueA(nullptr, "SeLockMemoryPrivilege", &tp.Privileges[0].Luid) &&
                    AdjustTokenPrivileges(token, FALSE, &tp, sizeof tp, nullptr, nullptr) &&
                    GetLastError() != ERROR_NOT_ALL_ASSIGNED;
    CloseHandle(token);
    return ok;
}

MEMORY_BASIC_INFORMATION memory_basic_information(const void* p)
{
    MEMORY_BASIC_INFORMATION info;
    fm_assert(VirtualQuery(p, &info, sizeof info) == sizeof info);
    return info;
}

void test_superpages_without_lock_memory_privilege()
{
    constexpr u32 superpage_bytes = 2 << 20, bytes = 65536, n = (1 << 20) / bytes + superpage_bytes / bytes + 1;
    if (sizeof(void*) != 8 || windows_enable_large_pages().page != superpage_bytes || !has_VirtualAlloc2())
        return;
    using R = slab::memory_resource<tag_superpages_without_lock_memory_privilege,
                                   without_guard_pages(single_threaded)>;
    char* regions[4];
    slab::detail::reenable_large_pages();
    {
        R r;
        const slab::allocator<test_object<bytes>, R> a{&r};
        char* p[n];
        p[0] = allocate_bytes(a);
        const slab::detail::arena& arena = r.arena();
        fm_assert(arena.bytes_until_superpages == 1 << 20);
        {
            const Corrade::Utility::Warning muted_warning_output{nullptr};
            fm_assert(set_lock_memory_privilege(false));
            for (u32 i = 1; i < n - 1; i++)
                p[i] = allocate_bytes(a);
            fm_assert(set_lock_memory_privilege(true));
            p[n - 1] = allocate_bytes(a);
        }
        fm_assert(!slab::detail::is_large_page_commit_enabled());
        fm_assert(slab::detail::large_page_commit_error() == ERROR_PRIVILEGE_NOT_HELD);
        fm_assert(arena.num_committed_superpages == 2);
        char* const superpage = arena.base + (1 << 20);
        regions[0] = arena.memory.data();
        regions[1] = superpage;
        regions[2] = superpage + superpage_bytes;
        regions[3] = superpage + 2 * superpage_bytes;
        for (u32 i = 0; i < n; i++)
        {
            fm_assert((uptr)p[i] % 16 == 0);
            write_pattern(p[i], bytes, i);
        }
        fm_assert(memory_state(superpage) == MEM_COMMIT);
        fm_assert(memory_state(superpage + superpage_bytes - 1) == MEM_COMMIT);
        fm_assert(!is_large_page(superpage));
        fm_assert(!is_large_page(regions[2]));
        for (u32 i = 1; i < 3; i++)
        {
            const auto info = memory_basic_information(regions[i]);
            fm_assert(info.AllocationBase == regions[i] && info.State == MEM_COMMIT);
        }
        for (u32 i = 0; i < n; i++)
        {
            fm_assert(has_pattern(p[i], bytes, i));
            a.deallocate(p[i]);
        }
    }
    for (char* x : regions)
        fm_assert(memory_state(x) == MEM_FREE);
    {
        R r;
        const slab::allocator<test_object<bytes>, R> a{&r};
        char* const p = allocate_bytes(a);
        fm_assert(r.arena().bytes_until_superpages == slab::tunables::no_superpages);
        a.deallocate(p);
    }
    slab::detail::reenable_large_pages();
    {
        R r;
        const slab::allocator<test_object<bytes>, R> a{&r};
        char* const p = allocate_bytes(a);
        fm_assert(r.arena().bytes_until_superpages == 1 << 20);
        a.deallocate(p);
    }
}
#endif

void test_guard_pages_in_slab_allocator()
{
    constexpr slab::tunables tunables{.buffer_source = slab::buffer_source::guard_pages, .has_pool_per_type = false};
    using R = slab::memory_resource<tag_guard_pages, tunables>;
    static_assert(!has_num_committed_slabs<R, 48, 16>);
    static_assert(!can_count_committed_slabs<slab::allocator<test_object<40>, R>>);
    R r;
    const slab::allocator<test_object<40>, R> a{&r};
    const usize page = virtual_memory::page_size();
    char* const p = allocate_bytes(a);
    char* const q = allocate_bytes(a);
    fm_assert((uptr)(p + 40) % page == 0 && (uptr)(q + 40) % page == 0 && p != q);
#if fm_ASAN
    fm_assert(is_poisoned(p - 1) && !is_poisoned(p) && !is_poisoned(p + 39));
#endif
    char* const s = static_cast<char*>(r.allocate<40, 8>());
    fm_assert((uptr)(s + 40) % page == 0 && a.num_allocated_buffers() == 3);
    r.deallocate<40, 8>(s);
    a.deallocate(p);
#ifdef _WIN32
    fm_assert(memory_state(p) == MEM_FREE);
#endif
#if fm_ASAN
    fm_assert(!is_poisoned(q));
#endif
    fm_assert(a.num_allocated_buffers() == 1);
    a.deallocate(q);

    char* const x = static_cast<char*>(r.allocate<8192, 8192>());
    char* const y = static_cast<char*>(r.allocate<65552, 16>());
    char* const z = static_cast<char*>(r.allocate<70000, 16>());
    char* const w = static_cast<char*>(r.allocate<65537, 1>());
    fm_assert((uptr)x % 8192 == 0 && (uptr)(x + 8192) % page == 0 && r.num_allocated_buffers<8192, 8192>() == 1);
    fm_assert((uptr)(y + 65552) % page == 0 && (uptr)(z + 70000) % page == 0 && (uptr)(w + 65537) % page == 0);
#if fm_ASAN
    fm_assert(is_poisoned(y - 1) && is_poisoned(z - 1) && !is_poisoned(z) && !is_poisoned(z + 69999));
    // ASan tracks 8-byte granules, so w - 1 shares w's.
    fm_assert(is_poisoned(w - 8) && !is_poisoned(w) && !is_poisoned(w + 65536));
#endif
    r.deallocate<8192, 8192>(x);
    r.deallocate<65552, 16>(y);
    r.deallocate<70000, 16>(z);
    r.deallocate<65537, 1>(w);
#ifdef _WIN32
    fm_assert(memory_state(x) == MEM_FREE && memory_state(y) == MEM_FREE && memory_state(z) == MEM_FREE);
    fm_assert(memory_state(w) == MEM_FREE);
#endif

    slab::std_allocator<u64, R> c{&r};
    constexpr usize num_elements[] = {16, 450, 8750};
    for (usize n : num_elements)
    {
        char* const v = reinterpret_cast<char*>(c.allocate(n));
        fm_assert((uptr)(v + n * sizeof(u64)) % page == 0);
#if fm_ASAN
        fm_assert(!is_poisoned(v + n * sizeof(u64) - 1) && is_poisoned(v - 1));
#endif
        c.deallocate(reinterpret_cast<u64*>(v), n);
#ifdef _WIN32
        fm_assert(memory_state(v) == MEM_FREE);
#endif
    }
    slab::std_allocator<char, R> d{&r};
    constexpr usize num_chars[] = {5, 5000};
    for (usize n : num_chars)
    {
        char* const t = d.allocate(n);
        fm_assert((uptr)(t + n) % page == 0);
        d.deallocate(t, n);
    }
    fm_assert(a.num_allocated_buffers() == 0 && r.num_allocated_buffers<8192, 8192>() == 0 && !r.arena().base);
}

#if defined _WIN32 || defined __linux__
struct memory_usage
{
    usize private_bytes = 0;
    u32 num_regions = 0;
};

memory_usage process_memory_usage()
{
    memory_usage ret;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters = {};
    fm_assert(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                   sizeof counters));
    ret.private_bytes = counters.PrivateUsage;
    MEMORY_BASIC_INFORMATION info;
    for (uptr address = 0; VirtualQuery((const void*)address, &info, sizeof info) == sizeof info;
         address = (uptr)info.BaseAddress + info.RegionSize)
        ret.num_regions += info.State != MEM_FREE && info.BaseAddress == info.AllocationBase;
#else
    std::FILE* const f = std::fopen("/proc/self/maps", "r");
    fm_assert(f);
    char line[4096], perms[5];
    unsigned long start, end;
    while (std::fgets(line, sizeof line, f))
        if (std::sscanf(line, "%lx-%lx %4s", &start, &end, perms) == 3)
        {
            ret.num_regions++;
            if (perms[0] == 'r' && perms[1] == 'w' && perms[3] == 'p')
                ret.private_bytes += end - start;
        }
    fm_assert(!std::ferror(f));
    std::fclose(f);
#endif
    return ret;
}

void test_pool_pointer_pages_committed_as_size_classes_get_used()
{
    constexpr slab::tunables tunables{.max_slab_bytes = 2 << 20, .buffer_source = slab::buffer_source::guard_pages,
                                      .has_pool_per_type = false};
    using R = slab::memory_resource<tag_pool_pointer_pages_committed_as_size_classes_get_used, tunables>;
    static_assert(R::num_size_classes * sizeof(uptr) > (2 << 20) * sizeof nullptr / 8 - 4096);
    constexpr u32 n = 16;
    HeapArray<R[n]> r{ValueInit};
    void* p[n];
    const usize charge = process_memory_usage().private_bytes;
    for (u32 i = 0; i < n; i++)
        p[i] = r[i].allocate<16, 16>();
    fm_assert(process_memory_usage().private_bytes < charge + n * (512 << 10));
    for (u32 i = 0; i < n; i++)
        r[i].deallocate<16, 16>(p[i]);
}

void test_pools_without_slabs_reserving_no_memory()
{
    using R = slab::memory_resource<tag_pools_without_slabs_reserving_no_memory,
                                   slab::tunables{.buffer_source = slab::buffer_source::guard_pages}>;
    R r;
    u32 num_pools = 0, last_index = (u32)-1;
    const u32 num_regions_before = process_memory_usage().num_regions;
    // Pools of each alignment have indexes of their own, which grow with the bytes.
    [&]<usize... I>(std::index_sequence<I...>) {
        ([&] {
            constexpr usize align = usize{16} << I;
            for (u32 bytes : array_size_classes)
            {
                const u32 index = R::array_size_class_index<align>(bytes);
                num_pools += index != last_index;
                last_index = index;
                r.deallocate_array<align>(r.allocate_array<align>(bytes), bytes);
            }
        }(), ...);
    }(std::make_index_sequence<10>{});
    fm_assert(num_pools >= 64 && process_memory_usage().num_regions < num_regions_before + num_pools / 4);
}
#endif

void test_arrays_above_largest_slab()
{
    using R = slab::memory_resource<tag_arrays_above_largest_slab, without_guard_pages(single_threaded)>;
    constexpr u32 slab_bytes = R::tunables.max_slab_bytes, extent_bytes = R::tunables.max_array_extent_bytes;
    static_assert(slab_bytes < extent_bytes && extent_bytes == slab::tunables{}.max_array_extent_bytes);
    constexpr u32 sizes[] = {slab_bytes + 16, extent_bytes, extent_bytes + 16};
    R r;
    const slab::detail::arena& arena = r.arena();
    slab::std_allocator<char, R> a{&r};
    auto is_in_arena = [&arena](const char* p) {
        return arena.base && (uptr)p - (uptr)arena.base < (usize)arena.bump_offset * 16;
    };
    char* p[std::size(sizes)];
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        p[i] = a.allocate(sizes[i]);
        write_pattern(p[i], sizes[i], i + 1);
    }
    fm_assert(is_in_arena(p[0]) && is_in_arena(p[1]) && !is_in_arena(p[2]));
    fm_assert(arena.num_allocated_array_extents == 2);
    for (u32 i = 0; i < std::size(sizes); i++)
        fm_assert(has_pattern(p[i], sizes[i], i + 1));
    a.deallocate(p[2], sizes[2]);
#ifdef _WIN32
    fm_assert(memory_state(p[2]) == MEM_FREE);
#endif
    a.deallocate(p[1], sizes[1]);
    a.deallocate(p[0], sizes[0]);
    fm_assert(arena.num_allocated_array_extents == 0);
}

struct tag_decommitted_free_extents;

template<slab::thread_model Model, bool HasSuperpages>
void test_decommitted_free_extents()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 256 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = HasSuperpages ? 1 << 20 : slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 56 << 20};
    using R = slab::memory_resource<tag_decommitted_free_extents, tunables>;
    // freed_later's extent is on a higher free list than freed's, so the allocations below take freed's
    // decommitted pages. Freeing all of either one's arrays starts a decommit pass.
    constexpr u32 live_bytes = 1 << 20, free_bytes = 20 << 20, later_free_bytes = 25 << 20;
    R r;
    char* const before = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const freed[] = {
        static_cast<char*>(r.template allocate_array<16>(free_bytes)),
        static_cast<char*>(r.template allocate_array<16>(free_bytes)),
        static_cast<char*>(r.template allocate_array<16>(free_bytes)),
    };
    char* const after = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const freed_later[] = {
        static_cast<char*>(r.template allocate_array<16>(later_free_bytes)),
        static_cast<char*>(r.template allocate_array<16>(later_free_bytes)),
        static_cast<char*>(r.template allocate_array<16>(later_free_bytes)),
    };
    char* const last = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    write_pattern(before, live_bytes, 193);
    for (u32 i = 0; i < std::size(freed); i++)
        write_pattern(freed[i], free_bytes, 197 + i * 11);
    write_pattern(after, live_bytes, 199);
    write_pattern(freed_later[1], later_free_bytes, 233);
    r.template deallocate_array<16>(freed[0], free_bytes);
    char* small = static_cast<char*>(r.template allocate_array<16>(65536));
    fm_assert(is_page_committed(freed[0] + (1 << 20)));
    r.template deallocate_array<16>(small, 65536);
    r.template deallocate_array<16>(freed[1], free_bytes);
    r.template deallocate_array<16>(freed[2], free_bytes);
    small = static_cast<char*>(r.template allocate_array<16>(65536));
    fm_assert(r.arena().num_extents_decommitted == 0);
    fm_assert(is_page_committed(freed[1] + (12 << 20)));
    for (char* p : freed_later)
        r.template deallocate_array<16>(p, later_free_bytes);
    r.template deallocate_array<16>(small, 65536);
    small = static_cast<char*>(r.template allocate_array<16>(65536));
    fm_assert(r.arena().num_extents_decommitted == 1);
    fm_assert(is_page_committed(freed_later[1] + (12 << 20)));
    u32 num_decommitted_pages = 0;
    for (u32 offset = 1 << 20; offset < free_bytes - (1 << 20); offset += 1 << 20)
        num_decommitted_pages += !is_page_committed(freed[1] + offset);
    fm_assert(num_decommitted_pages >= 16 || virtual_memory::is_lazy_decommit_supported());
    fm_assert(has_pattern(before, live_bytes, 193) && has_pattern(after, live_bytes, 199));
    write_pattern(small, 65536, 211);
    r.template deallocate_array<16>(small, 65536);
    char* const reused = static_cast<char*>(r.template allocate_array<8192>(free_bytes));
    fm_assert((uptr)reused % 8192 == 0 && reused >= freed[0] && reused + free_bytes <= freed[2] + free_bytes);
    write_pattern(reused, free_bytes, 223);
    fm_assert(has_pattern(reused, free_bytes, 223));
#ifdef _WIN32
    if (r.arena().bytes_until_superpages != slab::tunables::no_superpages)
        fm_assert(!is_large_page(reused + (2 << 20)) && !is_large_page(reused + free_bytes - 1));
#endif
    fm_assert(has_pattern(before, live_bytes, 193) && has_pattern(after, live_bytes, 199));
    r.template deallocate_array<8192>(reused, free_bytes);
    char* const split = static_cast<char*>(r.template allocate_array<8192>(2 << 20));
    char* const rest = static_cast<char*>(r.template allocate_array<16>(4 << 20));
    write_pattern(split, 2 << 20, 227);
    write_pattern(rest, 4 << 20, 229);
    fm_assert(has_pattern(split, 2 << 20, 227) && has_pattern(rest, 4 << 20, 229));
    fm_assert(has_pattern(before, live_bytes, 193) && has_pattern(after, live_bytes, 199));
    r.template deallocate_array<8192>(split, 2 << 20);
    r.template deallocate_array<16>(rest, 4 << 20);
    r.template deallocate_array<16>(before, live_bytes);
    r.template deallocate_array<16>(after, live_bytes);
    r.template deallocate_array<16>(last, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_release_unused_memory;

template<slab::thread_model Model>
void test_release_unused_memory()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 16 << 20,
                                      .max_array_extent_bytes = 4 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true};
    using R = slab::memory_resource<tag_release_unused_memory, tunables>;
    R r;
    r.release_unused_memory();
    const slab::allocator<test_object<1024>, R> a{&r};
    char* const object = allocate_bytes(a);
    char* const before = static_cast<char*>(r.template allocate_array<16>(65536));
    char* const freed = static_cast<char*>(r.template allocate_array<16>(2 << 20));
    char* const after = static_cast<char*>(r.template allocate_array<16>(65536));
    write_pattern(before, 65536, 193);
    write_pattern(freed, 2 << 20, 197);
    write_pattern(after, 65536, 199);
    if constexpr (Model == single_threaded)
    {
        a.deallocate(object);
        r.template deallocate_array<16>(freed, 2 << 20);
    }
    else
        run_threads<1>([&](u32) {
            a.deallocate(object);
            r.template deallocate_array<16>(freed, 2 << 20);
        });
    r.release_unused_memory();
    fm_assert(!is_page_committed(freed + (1 << 20)));
    const u64 num_extents_decommitted = r.arena().num_extents_decommitted;
    fm_assert(num_extents_decommitted > 0);
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 0);
    fm_assert(has_pattern(before, 65536, 193) && has_pattern(after, 65536, 199));
    char* const reused = static_cast<char*>(r.template allocate_array<8192>(3 << 20));
    write_pattern(reused, 3 << 20, 211);
    r.release_unused_memory();
    fm_assert(r.arena().num_extents_decommitted == num_extents_decommitted);
    fm_assert(has_pattern(reused, 3 << 20, 211));
    fm_assert(has_pattern(before, 65536, 193) && has_pattern(after, 65536, 199));
    r.template deallocate_array<8192>(reused, 3 << 20);
    r.template deallocate_array<16>(before, 65536);
    r.template deallocate_array<16>(after, 65536);
    r.release_unused_memory();
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_release_unused_memory_decommitting_extent_under_64_kib;

template<slab::thread_model Model>
void test_release_unused_memory_decommitting_extent_under_64_kib()
{
    using R = slab::memory_resource<tag_release_unused_memory_decommitting_extent_under_64_kib,
                                    without_guard_pages_or_superpages(Model)>;
    constexpr auto P = R::template pool_constants<48, 1>;
    static_assert(P.slab_bytes < 64 << 10 && P.num_buffers_in_first_slab == P.num_buffers_per_slab);
    constexpr u32 num_buffers_per_slab = P.num_buffers_per_slab, num_buffers = 3 * num_buffers_per_slab;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    Array<char*> p{NoInit, num_buffers};
    for (u32 i = 0; i < num_buffers; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 48, i);
    }
    char* const middle_of_freed_slab = p[num_buffers_per_slab + num_buffers_per_slab / 2];
    for (u32 i = num_buffers_per_slab; i < 2 * num_buffers_per_slab; i++)
        a.deallocate(p[i]);
    fm_assert(is_page_committed(middle_of_freed_slab));
    const u64 num_extents_decommitted = r.arena().num_extents_decommitted;
    r.release_unused_memory();
    fm_assert(r.arena().num_extents_decommitted > num_extents_decommitted);
    fm_assert(!is_page_committed(middle_of_freed_slab));
    fm_assert(a.num_committed_slabs() == 2);
    for (u32 i = 0; i < num_buffers; i++)
        if (i / num_buffers_per_slab != 1)
        {
            fm_assert(has_pattern(p[i], 48, i));
            a.deallocate(p[i]);
        }
    fm_assert(a.num_allocated_buffers() == 0);
}

struct tag_given_back_slab_under_64_kib_decommitted;

template<slab::thread_model Model>
void test_given_back_slab_under_64_kib_decommitted()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 32 << 10};
    using R = slab::memory_resource<tag_given_back_slab_under_64_kib_decommitted, tunables>;
    constexpr auto P = R::template pool_constants<48, 1>;
    static_assert(P.slab_bytes < 64 << 10 && P.num_buffers_in_first_slab == P.num_buffers_per_slab);
    constexpr u32 num_buffers_per_slab = P.num_buffers_per_slab, num_buffers = 4 * num_buffers_per_slab;
    // Arrays up to max_array_size_class_bytes come from a pool's slab.
    constexpr u32 array_bytes = slab::detail::max_array_size_class_bytes + 16;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    Array<char*> p{NoInit, num_buffers};
    for (u32 i = 0; i < num_buffers; i++)
        p[i] = allocate_bytes(a);
    void* const array = r.template allocate_array<16>(array_bytes);
    // The pool keeps slab 3, which empties first, and gives back slab 1, which lies between live slabs.
    for (u32 i = 3 * num_buffers_per_slab; i < num_buffers; i++)
        a.deallocate(p[i]);
    for (u32 i = num_buffers_per_slab; i < 2 * num_buffers_per_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_committed_slabs() == 3);
    const u64 num_extents_decommitted = r.arena().num_extents_decommitted;
    // The pass that started when slab 1 went back skipped its extent, which was freed since the last pass.
    r.template deallocate_array<16>(array, array_bytes);
    fm_assert(r.arena().num_extents_decommitted == num_extents_decommitted + 1);
    for (u32 i = 0; i < 3 * num_buffers_per_slab; i++)
        if (i / num_buffers_per_slab != 1)
            a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

struct tag_release_unused_memory_giving_back_slab_emptied_twice;

// Under multi_threaded, freeing the last buffer of the slab a pool keeps empty doesn't merge its bit.
template<slab::thread_model Model>
void test_release_unused_memory_giving_back_slab_emptied_twice()
{
    using R = slab::memory_resource<tag_release_unused_memory_giving_back_slab_emptied_twice,
                                    without_guard_pages_or_superpages(Model)>;
    constexpr auto P = R::template pool_constants<sizeof(same_size_a), alignof(same_size_a)>;
    R r;
    const slab::allocator<same_size_a, R> a{&r};
    const slab::allocator<same_size_b, R> b{&r};
    char* const p = allocate_bytes(a);
    a.deallocate(p);
    fm_assert(allocate_bytes(a) == p);
    a.deallocate(p);
    r.release_unused_memory();
    fm_assert(!is_page_committed(p + P.first_slab_bytes / 2));
    char* const q = allocate_bytes(b);
    fm_assert(q == p);
    b.deallocate(q);
}

struct tag_full_reservation_reusing_slab_emptied_twice;

template<slab::thread_model Model>
void test_full_reservation_reusing_slab_emptied_twice()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 1 << 20,
                                      .max_first_slab_bytes = 64 << 10,
                                      .max_array_extent_bytes = 65536,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_full_reservation_reusing_slab_emptied_twice, tunables>;
    R r;
    const slab::allocator<same_size_a, R> a{&r};
    const slab::allocator<same_size_b, R> b{&r};
    char* const p = allocate_bytes(a);
    const slab::detail::arena& arena = r.arena();
    Array<void*> arrays{NoInit, tunables.arena_reservation_bytes / 65536};
    u32 num_arrays = 0;
    while ((usize)(arena.max_bump_offset - arena.bump_offset) * 16 >= 65536)
        arrays[num_arrays++] = r.template allocate_array<16>(65536);
    // Arrays up to 32 KiB would take a slab.
    const usize remaining_bytes = (usize)(arena.max_bump_offset - arena.bump_offset) * 16;
    void* const last_array = remaining_bytes > 32768 ? r.template allocate_array<16>(remaining_bytes) : nullptr;
    a.deallocate(p);
    fm_assert(allocate_bytes(a) == p);
    a.deallocate(p);
    b.deallocate(allocate_bytes(b));
    for (u32 i = 0; i < num_arrays; i++)
        r.template deallocate_array<16>(arrays[i], 65536);
    if (last_array)
        r.template deallocate_array<16>(last_array, remaining_bytes);
}

struct tag_release_unused_memory_keeping_superpages_held_in_part;

void test_release_unused_memory_keeping_superpages_held_in_part()
{
    constexpr u32 superpage_bytes = 2 << 20, boundary = 1 << 20;
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = boundary,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_release_unused_memory_keeping_superpages_held_in_part, tunables>;
    // freed takes part of the 2 MiB pages starting 1 and 5 MiB past the base, and all of the one at 3 MiB.
    constexpr u32 before_bytes = 2 << 20, freed_bytes = 7 << 19, after_bytes = 1 << 20;
    R r;
    char* const before = static_cast<char*>(r.allocate_array<16>(before_bytes));
    char* const freed = static_cast<char*>(r.allocate_array<16>(freed_bytes));
    char* const after = static_cast<char*>(r.allocate_array<16>(after_bytes));
    const slab::detail::arena& arena = r.arena();
    const bool has_superpages = arena.bytes_until_superpages != slab::tunables::no_superpages;
    fm_assert(before == arena.base && freed == before + before_bytes && after == freed + freed_bytes);
    write_pattern(before, before_bytes, 193);
    write_pattern(freed, freed_bytes, 197);
    write_pattern(after, after_bytes, 199);
    r.deallocate_array<16>(freed, freed_bytes);
    r.release_unused_memory();
    char* const superpages = arena.base + boundary;
    fm_assert(!is_page_committed(superpages + superpage_bytes));
    fm_assert(!is_page_committed(superpages + 2 * superpage_bytes - 1));
    fm_assert(is_page_committed(freed + 65536) == has_superpages);
    fm_assert(is_page_committed(after - 65536) == has_superpages);
    fm_assert(has_pattern(before, before_bytes, 193) && has_pattern(after, after_bytes, 199));
    r.deallocate_array<16>(before, before_bytes);
    r.deallocate_array<16>(after, after_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_release_unused_memory_skipping_extent_without_whole_superpage;

void test_release_unused_memory_skipping_extent_without_whole_superpage()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = 1 << 20,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_release_unused_memory_skipping_extent_without_whole_superpage, tunables>;
    // freed is the 2 MiB page 3 MiB past the base, so its free extent's pages hold no whole 2 MiB page.
    constexpr u32 before_bytes = 3 << 20, freed_bytes = 2 << 20, after_bytes = 1 << 20;
    R r;
    char* const before = static_cast<char*>(r.allocate_array<16>(before_bytes));
    char* const freed = static_cast<char*>(r.allocate_array<16>(freed_bytes));
    char* const after = static_cast<char*>(r.allocate_array<16>(after_bytes));
    const slab::detail::arena& arena = r.arena();
    const bool has_superpages = arena.bytes_until_superpages != slab::tunables::no_superpages;
    fm_assert(before == arena.base && freed == before + before_bytes && after == freed + freed_bytes);
    write_pattern(freed, freed_bytes, 197);
    r.deallocate_array<16>(freed, freed_bytes);
    const u64 num_extents_decommitted = arena.num_extents_decommitted;
    r.release_unused_memory();
    fm_assert(arena.num_extents_decommitted == num_extents_decommitted + (has_superpages ? 0 : 1));
    fm_assert(is_page_committed(freed + 65536) == has_superpages);
    char* const reused = static_cast<char*>(r.allocate_array<16>(freed_bytes));
    fm_assert(reused == freed);
    write_pattern(reused, freed_bytes, 211);
    fm_assert(has_pattern(reused, freed_bytes, 211));
    r.deallocate_array<16>(reused, freed_bytes);
    r.deallocate_array<16>(before, before_bytes);
    r.deallocate_array<16>(after, after_bytes);
    fm_assert(arena.num_allocated_array_extents == 0);
}

struct tag_release_unused_memory_skipping_extent_without_committed_whole_superpage;

void test_release_unused_memory_skipping_extent_without_committed_whole_superpage()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = 1 << 20,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_release_unused_memory_skipping_extent_without_committed_whole_superpage,
                                    tunables>;
    // Only one of freed's 2 MiB pages can be decommitted, the one 5 MiB past the base. Merging freed_later
    // adds none, since after holds part of the 2 MiB page at 7 MiB.
    constexpr u32 before_bytes = 3 << 20, freed_bytes = 9 << 19, freed_later_bytes = 1 << 20;
    constexpr u32 after_bytes = 1 << 20, reused_bytes = 4 << 20;
    R r;
    char* const before = static_cast<char*>(r.allocate_array<16>(before_bytes));
    char* const freed = static_cast<char*>(r.allocate_array<16>(freed_bytes));
    char* const freed_later = static_cast<char*>(r.allocate_array<16>(freed_later_bytes));
    char* const after = static_cast<char*>(r.allocate_array<16>(after_bytes));
    const slab::detail::arena& arena = r.arena();
    const bool has_superpages = arena.bytes_until_superpages != slab::tunables::no_superpages;
    fm_assert(before == arena.base && freed == before + before_bytes && freed_later == freed + freed_bytes &&
              after == freed_later + freed_later_bytes);
    write_pattern(freed, freed_bytes, 197);
    write_pattern(freed_later, freed_later_bytes, 199);
    r.deallocate_array<16>(freed, freed_bytes);
    r.release_unused_memory();
    fm_assert(!is_page_committed(arena.base + (5 << 20)));
    r.deallocate_array<16>(freed_later, freed_later_bytes);
    const u64 num_extents_decommitted = arena.num_extents_decommitted;
    r.release_unused_memory();
    fm_assert(arena.num_extents_decommitted == num_extents_decommitted + (has_superpages ? 0 : 1));
    fm_assert(is_page_committed(freed_later + 65536) == has_superpages);
    char* const reused = static_cast<char*>(r.allocate_array<16>(reused_bytes));
    fm_assert(reused == freed);
    write_pattern(reused, reused_bytes, 211);
    fm_assert(has_pattern(reused, reused_bytes, 211));
    r.deallocate_array<16>(reused, reused_bytes);
    r.deallocate_array<16>(before, before_bytes);
    r.deallocate_array<16>(after, after_bytes);
    fm_assert(arena.num_allocated_array_extents == 0);
}

struct tag_superpages_of_free_extents;

template<bool IsFreeSuperpageKeptCommitted>
void test_superpages_of_free_extents()
{
    constexpr u32 superpage_bytes = 2 << 20, boundary = 1 << 20;
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = boundary,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 2 << 20,
                                      .is_free_superpage_kept_committed = IsFreeSuperpageKeptCommitted};
    using R = slab::memory_resource<tag_superpages_of_free_extents, tunables>;
    // freed holds the 2 MiB pages starting 3, 5 and 7 MiB past the base.
    constexpr u32 before_bytes = 2 << 20, freed_bytes = 8 << 20, live_bytes = 1 << 20;
    R r;
    char* const before = static_cast<char*>(r.template allocate_array<16>(before_bytes));
    char* const freed = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
    char* const after = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const freed_later = static_cast<char*>(r.template allocate_array<16>(superpage_bytes));
    char* const last = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    const slab::detail::arena& arena = r.arena();
    const bool has_superpages = arena.bytes_until_superpages != slab::tunables::no_superpages;
    const bool is_kept_committed = has_superpages && IsFreeSuperpageKeptCommitted;
    char* const superpage = arena.base + boundary + superpage_bytes;
    fm_assert(before == arena.base && freed == before + before_bytes);
    write_pattern(freed, freed_bytes, 197);
    r.template deallocate_array<16>(freed, freed_bytes);
    r.template deallocate_array<16>(freed_later, superpage_bytes);
    if (is_kept_committed)
        fm_assert(is_page_committed(superpage));
    else
        fm_assert(virtual_memory::is_lazy_decommit_supported() || !is_page_committed(superpage));
    fm_assert(arena.num_extents_decommitted == (is_kept_committed ? 0 : 1));
#ifdef _WIN32
    if (is_kept_committed)
        check_large_page_backing(superpage);
#endif
    r.release_unused_memory();
    fm_assert(!is_page_committed(superpage) && arena.num_extents_decommitted > 0);
    char* const reused = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
    fm_assert(reused == freed);
    write_pattern(reused, freed_bytes, 211);
#ifdef _WIN32
    if (has_superpages)
    {
        if constexpr (IsFreeSuperpageKeptCommitted)
            check_large_page_backing(superpage);
        else
            fm_assert(!is_large_page(superpage));
    }
#endif
    fm_assert(has_pattern(reused, freed_bytes, 211));
    r.template deallocate_array<16>(reused, freed_bytes);
    r.template deallocate_array<16>(before, before_bytes);
    r.template deallocate_array<16>(after, live_bytes);
    r.template deallocate_array<16>(last, live_bytes);
    fm_assert(arena.num_allocated_array_extents == 0);
}

struct tag_reused_free_memory_postpones_decommitting;

template<slab::thread_model Model>
void test_reused_free_memory_postpones_decommitting()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 256 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_reused_free_memory_postpones_decommitting, tunables>;
    constexpr u32 live_bytes = 1 << 20, free_bytes = 24 << 20;
    R r;
    char* const freed[] = {
        static_cast<char*>(r.template allocate_array<16>(free_bytes)),
        static_cast<char*>(r.template allocate_array<16>(free_bytes)),
        static_cast<char*>(r.template allocate_array<16>(free_bytes)),
    };
    char* const between = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* reused = static_cast<char*>(r.template allocate_array<16>(free_bytes));
    char* const last = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    for (char* p : freed)
        r.template deallocate_array<16>(p, free_bytes);
    for (u32 i = 0; i < 4; i++)
    {
        r.template deallocate_array<16>(reused, free_bytes);
        reused = static_cast<char*>(r.template allocate_array<16>(free_bytes));
    }
    fm_assert(r.arena().num_extents_decommitted == 0);
    r.release_unused_memory();
    fm_assert(r.arena().num_extents_decommitted > 0);
    r.template deallocate_array<16>(reused, free_bytes);
    r.template deallocate_array<16>(between, live_bytes);
    r.template deallocate_array<16>(last, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_automatic_decommitting;

template<slab::thread_model Model, slab::decommit_policy DecommitPolicy, bool IsFreeExtentDecommittedLazily>
void test_automatic_decommitting()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 256 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = DecommitPolicy,
                                      .is_free_extent_decommitted_lazily = IsFreeExtentDecommittedLazily};
    using R = slab::memory_resource<tag_automatic_decommitting, tunables>;
    constexpr bool is_decommitting_automatic = DecommitPolicy != slab::decommit_policy::none;
    // Freeing either set starts a decommit pass under the default freed_byte_decommit_threshold.
    // The second pass decommits the first set, which the first pass skips as freed since the pass before.
    constexpr u32 live_bytes = 1 << 20, free_bytes = 24 << 20;
    R r;
    char* freed[2][3];
    char* live[2];
    for (u32 i = 0; i < 2; i++)
    {
        for (char*& p : freed[i])
            p = static_cast<char*>(r.template allocate_array<16>(free_bytes));
        live[i] = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    }
    for (u32 i = 0; i < 2; i++)
    {
        for (char* p : freed[i])
        {
            write_pattern(p, free_bytes, 251 + i * 6);
            r.template deallocate_array<16>(p, free_bytes);
        }
        char* const small = static_cast<char*>(r.template allocate_array<16>(65536));
        r.template deallocate_array<16>(small, 65536);
    }
    char* const page = freed[0][1] + (12 << 20);
    fm_assert(r.arena().num_extents_decommitted == (is_decommitting_automatic ? 1 : 0));
    if (!is_decommitting_automatic)
        fm_assert(is_page_committed(page));
    else if (!IsFreeExtentDecommittedLazily || !virtual_memory::is_lazy_decommit_supported())
        fm_assert(!is_page_committed(page));
    r.release_unused_memory();
    fm_assert(r.arena().num_extents_decommitted > 0 && !is_page_committed(page));
    for (char* p : live)
        r.template deallocate_array<16>(p, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

static_assert(slab::fixed_point_fraction{1}.numerator == slab::fixed_point_fraction::denominator);
static_assert(slab::fixed_point_fraction{.1}.numerator == 1677722);

struct tag_decommit_pass_from_high_to_low_watermark;

template<slab::thread_model Model>
void test_decommit_pass_from_high_to_low_watermark()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 256 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::committed_free_byte_watermarks,
                                      .freed_byte_decommit_threshold = 4 << 20,
                                      .committed_free_byte_high_watermark_fraction = .25,
                                      .min_committed_free_byte_high_watermark = 1 << 20,
                                      .committed_free_byte_low_watermark_fraction = .25,
                                      .is_free_extent_decommitted_lazily = false};
    using R = slab::memory_resource<tag_decommit_pass_from_high_to_low_watermark, tunables>;
    constexpr u32 live_bytes = 32 << 20, freed_bytes = 4 << 20, spacer_bytes = 1 << 20;
    constexpr u32 large_bytes = freed_bytes + 16;
    R r;
    char* const live = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* freed[3];
    char* spacers[3];
    for (u32 i = 0; i < 3; i++)
    {
        freed[i] = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
        spacers[i] = static_cast<char*>(r.template allocate_array<16>(spacer_bytes));
    }
    // The third free crosses the high watermark, a quarter of the 35 MiB allocated. A pass skips extents freed
    // since the pass before it, so this one decommits nothing.
    for (u32 i = 0; i < 3; i++)
    {
        write_pattern(freed[i], freed_bytes, 257 + i * 6);
        r.template deallocate_array<16>(freed[i], freed_bytes);
        fm_assert((r.arena().num_automatic_decommit_passes > 0) == (i == 2));
    }
    // Each allocation checks whether a pass is due. Free extents exceed the high watermark, but no pass starts
    // before freed_byte_decommit_threshold more bytes are freed. large is too big for a free extent.
    char* const large = static_cast<char*>(r.template allocate_array<16>(large_bytes));
    fm_assert(r.arena().num_automatic_decommit_passes == 1 && r.arena().num_extents_decommitted == 0);
    // Both watermarks are 8.75 MiB again. Decommitting the two oldest free extents reaches that.
    r.template deallocate_array<16>(large, large_bytes);
    fm_assert(r.arena().num_automatic_decommit_passes == 2);
    u32 num_decommitted = 0;
    for (char* p : freed)
        num_decommitted += !is_page_committed(p + (2 << 20));
    fm_assert(num_decommitted == 2 && r.arena().num_extents_decommitted == 2);
    fm_assert(is_page_committed(freed[2] + (2 << 20)));
    for (char* p : spacers)
        r.template deallocate_array<16>(p, spacer_bytes);
    r.template deallocate_array<16>(live, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_merged_extent_counting_only_committed_bytes;

template<slab::thread_model Model>
void test_merged_extent_counting_only_committed_bytes()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 256 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .uncoalesced_byte_coalesce_threshold = 1 << 20};
    using R = slab::memory_resource<tag_merged_extent_counting_only_committed_bytes, tunables>;
    constexpr u32 decommitted_bytes = 4 << 20, freed_bytes = 1 << 20, live_bytes = 1 << 20;
    constexpr u32 unit = slab::detail::arena::bytes_per_pagemap_entry;
    R r;
    const slab::detail::arena& arena = r.arena();
    char* const decommitted = static_cast<char*>(r.template allocate_array<16>(decommitted_bytes));
    char* const freed = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
    char* const live = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    r.template deallocate_array<16>(decommitted, decommitted_bytes);
    r.release_unused_memory();
    fm_assert(arena.decommittable_free_extent_bytes == 0);
    // The next allocation merges freed with the decommitted extent, and is too large to take from it.
    r.template deallocate_array<16>(freed, freed_bytes);
    char* const large = static_cast<char*>(r.template allocate_array<16>(8 << 20));
    fm_assert(arena.num_uncoalesced_array_extents == 0);
    // Only freed's extent and the decommitted extent's last unit count as committed.
    fm_assert(arena.decommittable_free_extent_bytes > freed_bytes &&
              arena.decommittable_free_extent_bytes <= freed_bytes + 3 * unit);
    char* const split = static_cast<char*>(r.template allocate_array<16>(2 << 20));
    fm_assert(split == decommitted);
    fm_assert(arena.decommittable_free_extent_bytes > freed_bytes &&
              arena.decommittable_free_extent_bytes <= freed_bytes + 3 * unit);
    r.template deallocate_array<16>(split, 2 << 20);
    r.template deallocate_array<16>(large, 8 << 20);
    r.template deallocate_array<16>(live, live_bytes);
    fm_assert(arena.num_allocated_array_extents == 0);
}

struct tag_reused_older_free_extents_not_postponing_decommitting;

template<slab::thread_model Model>
void test_reused_older_free_extents_not_postponing_decommitting()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 4 << 20};
    using R = slab::memory_resource<tag_reused_older_free_extents_not_postponing_decommitting, tunables>;
    constexpr u32 older_bytes = 16 << 20, live_bytes = 1 << 20, freed_bytes = 1 << 20, reused_bytes = 2 << 20;
    constexpr u32 num_freed = 5;
    R r;
    char* const older = static_cast<char*>(r.template allocate_array<16>(older_bytes));
    char* const between = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* freed[num_freed];
    for (char*& p : freed)
        p = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
    char* const last = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const unreused_part_of_older = older + (12 << 20);
    write_pattern(unreused_part_of_older, 65536, 241);
    r.template deallocate_array<16>(older, older_bytes);
    char* const small = static_cast<char*>(r.template allocate_array<16>(65536));
    // In every thread model, decommit_extents_on_free_lists() has now run once and skipped older.
    fm_assert(r.arena().num_extents_decommitted == 0 && is_page_committed(unreused_part_of_older));
    char* reused[num_freed];
    for (u32 i = 0; i < num_freed; i++)
    {
        r.template deallocate_array<16>(freed[i], freed_bytes);
        reused[i] = static_cast<char*>(r.template allocate_array<16>(reused_bytes));
    }
    fm_assert(r.arena().num_extents_decommitted == 1);
    fm_assert(virtual_memory::is_lazy_decommit_supported() || !is_page_committed(unreused_part_of_older));
    for (char* p : reused)
        r.template deallocate_array<16>(p, reused_bytes);
    r.template deallocate_array<16>(small, 65536);
    r.template deallocate_array<16>(between, live_bytes);
    r.template deallocate_array<16>(last, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_decommit_delay_in_passes;

template<slab::thread_model Model, u8 DecommitDelayInPasses>
void test_decommit_delay_in_passes()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 4 << 20,
                                      .decommit_delay_in_passes = DecommitDelayInPasses,
                                      .is_free_extent_decommitted_lazily = false};
    using R = slab::memory_resource<tag_decommit_delay_in_passes, tunables>;
    constexpr u32 older_bytes = 8 << 20, freed_bytes = 4 << 20, live_bytes = 1 << 20;
    R r;
    char* const older = static_cast<char*>(r.template allocate_array<16>(older_bytes));
    char* const between = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* freed[DecommitDelayInPasses + 1];
    char* spacers[DecommitDelayInPasses + 1];
    for (u32 i = 0; i < DecommitDelayInPasses; i++)
    {
        freed[i] = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
        spacers[i] = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    }
    char* const page = older + (4 << 20);
    write_pattern(page, 65536, 239);
    r.template deallocate_array<16>(older, older_bytes);
    // Each free reaches freed_byte_decommit_threshold. In both thread models, a pass runs by the next allocation.
    for (u32 i = 0; i <= DecommitDelayInPasses; i++)
    {
        if (i > 0)
            r.template deallocate_array<16>(freed[i - 1], freed_bytes);
        char* const small = static_cast<char*>(r.template allocate_array<16>(65536));
        r.template deallocate_array<16>(small, 65536);
        fm_assert(r.arena().num_automatic_decommit_passes == i + 1);
        fm_assert(is_page_committed(page) == i < DecommitDelayInPasses);
    }
    for (u32 i = 0; i < DecommitDelayInPasses; i++)
        r.template deallocate_array<16>(spacers[i], live_bytes);
    r.template deallocate_array<16>(between, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_pass_limited_to_minimum_committed_free_bytes;

template<bool IsPassLimited>
void test_pass_limited_to_minimum_committed_free_bytes()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 4 << 20,
                                      .decommit_delay_in_passes = 0,
                                      .is_pass_limited_to_minimum_committed_free_bytes = IsPassLimited,
                                      .is_free_extent_decommitted_lazily = false};
    using R = slab::memory_resource<tag_pass_limited_to_minimum_committed_free_bytes, tunables>;
    constexpr u32 older_bytes = 8 << 20, freed_bytes = 4 << 20, reused_bytes = 2 << 20, live_bytes = 1 << 20;
    R r;
    char* const older = static_cast<char*>(r.template allocate_array<16>(older_bytes));
    char* const between = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const freed = static_cast<char*>(r.template allocate_array<16>(freed_bytes));
    char* const last = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const older_page = older + (4 << 20);
    char* const freed_page = freed + (2 << 20);
    write_pattern(older_page, 65536, 233);
    write_pattern(freed_page, 65536, 227);
    // The arena starts with no free extents, so a limited first pass decommits nothing.
    r.template deallocate_array<16>(older, older_bytes);
    fm_assert(r.arena().num_automatic_decommit_passes == 1 && is_page_committed(older_page) == IsPassLimited);
    char* const reused = static_cast<char*>(r.template allocate_array<16>(reused_bytes));
    fm_assert(reused == older);
    // A limited pass decommits at most the 6 MiB left of older, which stayed free since this allocation.
    r.template deallocate_array<16>(freed, freed_bytes);
    fm_assert(r.arena().num_automatic_decommit_passes == 2 && !is_page_committed(older_page));
    fm_assert(is_page_committed(freed_page) == IsPassLimited);
    r.template deallocate_array<16>(reused, reused_bytes);
    r.template deallocate_array<16>(between, live_bytes);
    r.template deallocate_array<16>(last, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_committed_free_extent_preferred;

template<bool IsCommittedFreeExtentPreferred>
void test_committed_free_extent_preferred()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 16 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .freed_byte_decommit_threshold = 6 << 20,
                                      .is_committed_free_extent_preferred = IsCommittedFreeExtentPreferred,
                                      .is_free_extent_decommitted_lazily = false};
    using R = slab::memory_resource<tag_committed_free_extent_preferred, tunables>;
    // larger_bytes' extent is on the list after same_size_bytes', in the same first-level index.
    constexpr u32 same_size_bytes = 4 << 20, larger_bytes = (4 << 20) + (128 << 10);
    constexpr u32 filler_bytes = 2 << 20, live_bytes = 1 << 20;
    R r;
    char* spacers[4];
    char* const decommitted = static_cast<char*>(r.template allocate_array<16>(same_size_bytes));
    spacers[0] = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const filler = static_cast<char*>(r.template allocate_array<16>(filler_bytes));
    spacers[1] = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const committed = static_cast<char*>(r.template allocate_array<16>(same_size_bytes));
    spacers[2] = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    char* const larger = static_cast<char*>(r.template allocate_array<16>(larger_bytes));
    spacers[3] = static_cast<char*>(r.template allocate_array<16>(live_bytes));
    write_pattern(decommitted + (2 << 20), 65536, 223);
    write_pattern(committed + (2 << 20), 65536, 211);
    // The second pass decommits the extents the first one skipped and puts decommitted at its list's head.
    r.template deallocate_array<16>(decommitted, same_size_bytes);
    r.template deallocate_array<16>(filler, filler_bytes);
    r.template deallocate_array<16>(committed, same_size_bytes);
    r.template deallocate_array<16>(larger, larger_bytes);
    fm_assert(r.arena().num_automatic_decommit_passes == 2);
    fm_assert(!is_page_committed(decommitted + (2 << 20)) && is_page_committed(committed + (2 << 20)));
    char* const first = static_cast<char*>(r.template allocate_array<16>(same_size_bytes));
    char* const second = static_cast<char*>(r.template allocate_array<16>(same_size_bytes));
    fm_assert(first == (IsCommittedFreeExtentPreferred ? committed : decommitted));
    fm_assert(second == (IsCommittedFreeExtentPreferred ? larger : committed));
    r.template deallocate_array<16>(first, same_size_bytes);
    r.template deallocate_array<16>(second, same_size_bytes);
    for (char* p : spacers)
        r.template deallocate_array<16>(p, live_bytes);
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

struct tag_slabs_given_back_by_merge_decommitted;

template<slab::thread_model Model>
void test_slabs_given_back_by_merge_decommitted()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true,
                                      .freed_byte_decommit_threshold = 1 << 20};
    using R = slab::memory_resource<tag_slabs_given_back_by_merge_decommitted, tunables>;
    constexpr u32 num_full_slabs = 40, max_buffers = 4096;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    char* buffers[max_buffers];
    u32 n = 0;
    while (a.num_committed_slabs() <= num_full_slabs)
    {
        fm_assert(n < max_buffers);
        buffers[n++] = allocate_bytes(a);
    }
    for (u32 i = 0; i < n; i++)
        a.deallocate(buffers[i]);
    // The frees gave back every slab but the one the pool keeps.
    fm_assert(a.num_committed_slabs() == 1);
    fm_assert(r.arena().num_extents_decommitted > 0);
}

struct tag_random_arrays_with_frequent_automatic_decommitting;

// The arena checks its decommit worklist after each pass, in Debug3 builds only.
template<slab::thread_model Model, u32 BytesUntilSuperpages, bool IsFreeSuperpageKeptCommitted,
         slab::decommit_policy DecommitPolicy, bool IsCommittedFreeExtentPreferred = false>
void test_random_arrays_with_frequent_automatic_decommitting()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 512 << 20,
                                      .max_array_extent_bytes = 4 << 20,
                                      .bytes_until_superpages = BytesUntilSuperpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = DecommitPolicy,
                                      .freed_byte_decommit_threshold = 1 << 20,
                                      .committed_free_byte_high_watermark_fraction = .125,
                                      .min_committed_free_byte_high_watermark = 1 << 20,
                                      .committed_free_byte_low_watermark_fraction = .0625,
                                      .is_committed_free_extent_preferred = IsCommittedFreeExtentPreferred,
                                      .is_free_superpage_kept_committed = IsFreeSuperpageKeptCommitted};
    using R = slab::memory_resource<tag_random_arrays_with_frequent_automatic_decommitting, tunables>;
    constexpr u32 num_arrays = 64, num_replacements = 2048, min_bytes = 33 << 10, max_bytes = 2 << 20;
    R r;
    Random::splitmix64 rng;
    char* arrays[num_arrays];
    u32 bytes[num_arrays];
    u64 tags[num_arrays];
    const auto allocate_tagged_array = [&](u32 i) {
        bytes[i] = min_bytes + (u32)(next(rng) % (max_bytes - min_bytes)) / 16 * 16;
        arrays[i] = static_cast<char*>(r.template allocate_array<16>(bytes[i]));
        tags[i] = next(rng);
        std::memcpy(arrays[i], &tags[i], sizeof(u64));
        std::memcpy(arrays[i] + bytes[i] - sizeof(u64), &tags[i], sizeof(u64));
    };
    const auto deallocate_tagged_array = [&](u32 i) {
        u64 first_tag, last_tag;
        std::memcpy(&first_tag, arrays[i], sizeof(u64));
        std::memcpy(&last_tag, arrays[i] + bytes[i] - sizeof(u64), sizeof(u64));
        fm_assert(first_tag == tags[i] && last_tag == tags[i]);
        r.template deallocate_array<16>(arrays[i], bytes[i]);
    };
    for (u32 i = 0; i < num_arrays; i++)
        allocate_tagged_array(i);
    for (u32 k = 0; k < num_replacements; k++)
    {
        const u32 i = (u32)(next(rng) % num_arrays);
        deallocate_tagged_array(i);
        allocate_tagged_array(i);
    }
    fm_assert(r.arena().num_extents_decommitted > 0);
    r.release_unused_memory();
    for (u32 i = 0; i < num_arrays; i++)
        deallocate_tagged_array(i);
    fm_assert(r.arena().num_allocated_array_extents == 0);
    r.release_unused_memory();
    // Extent bounds read from a stale pagemap entry would leave bytes outside every free extent.
    fm_assert(r.arena().free_extent_bytes == (u64)r.arena().bump_offset * 16);
}

struct tag_small_reservation_with_superpages;

template<u32 BytesUntilSuperpages>
void test_small_reservation_with_superpages()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 1 << 20,
                                      .max_array_extent_bytes = 65536,
                                      .bytes_until_superpages = BytesUntilSuperpages,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_small_reservation_with_superpages, tunables>;
    R r;
    for (u32 round = 0; round < 3; round++)
    {
        char* const p = static_cast<char*>(r.template allocate<65536, 16>());
        write_pattern(p, 65536, round + 193);
        fm_assert(has_pattern(p, 65536, round + 193));
        r.template deallocate<65536, 16>(p);
        r.release_unused_memory();
    }
    fm_assert((r.template num_allocated_buffers<65536, 16>() == 0));
}

} // namespace

void run_slab_allocator_virtual_memory_tests()
{
    test_large_buffers();
    test_resource_objects();
    test_arena_base_alignment<without_guard_pages(single_threaded)>();
    test_arena_base_alignment<slab::tunables{.bytes_until_superpages = 192 << 10,
                                            .buffer_source = slab::buffer_source::slabs,
                                            .is_empty_slab_given_back = true}>();
    test_arena_base_alignment<slab::tunables{.arena_reservation_bytes = usize{1} << 30, .max_slab_bytes = 8192,
                                            .buffer_source = slab::buffer_source::slabs,
                                            .is_empty_slab_given_back = true}>();
    test_buffers_on_both_sides_of_bytes_until_superpages<without_guard_pages(single_threaded)>();
    test_buffers_on_both_sides_of_bytes_until_superpages<without_guard_pages(multi_threaded)>();
    test_buffers_on_both_sides_of_bytes_until_superpages<without_guard_pages_or_superpages(single_threaded)>();
    test_commits_past_bytes_until_superpages<without_guard_pages(single_threaded)>();
    test_commits_past_bytes_until_superpages<without_guard_pages_or_superpages(single_threaded)>();
#ifdef __linux__
    test_arena_without_huge_pages_below_bytes_until_superpages<without_guard_pages(single_threaded)>();
    test_arena_without_huge_pages_below_bytes_until_superpages<without_guard_pages_or_superpages(single_threaded)>();
#endif
    test_small_reservation_filled_to_last_slab();
    test_small_reservation_with_superpages<0>();
    test_small_reservation_with_superpages<65536>();
#ifdef _WIN32
    test_superpages_without_lock_memory_privilege();
#endif
    test_guard_pages_in_slab_allocator();
#if defined _WIN32 || defined __linux__
    test_pool_pointer_pages_committed_as_size_classes_get_used();
    test_pools_without_slabs_reserving_no_memory();
#endif
    test_release_unused_memory<single_threaded>();
    test_release_unused_memory<multi_threaded>();
    test_release_unused_memory_decommitting_extent_under_64_kib<single_threaded>();
    test_release_unused_memory_decommitting_extent_under_64_kib<multi_threaded>();
    test_given_back_slab_under_64_kib_decommitted<single_threaded>();
    test_given_back_slab_under_64_kib_decommitted<multi_threaded>();
    test_release_unused_memory_giving_back_slab_emptied_twice<single_threaded>();
    test_release_unused_memory_giving_back_slab_emptied_twice<multi_threaded>();
    test_full_reservation_reusing_slab_emptied_twice<single_threaded>();
    test_full_reservation_reusing_slab_emptied_twice<multi_threaded>();
    test_release_unused_memory_keeping_superpages_held_in_part();
    test_release_unused_memory_skipping_extent_without_whole_superpage();
    test_release_unused_memory_skipping_extent_without_committed_whole_superpage();
#ifdef __linux__
    // Linux faults in 4 KiB pages when it has no free 2 MiB block. Disabling THP makes that happen every run.
    if (const int saved_thp_disable = prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0); saved_thp_disable >= 0)
    {
        fm_assert(prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0) == 0);
        test_release_unused_memory_skipping_extent_without_committed_whole_superpage();
        // PR_GET_THP_DISABLE returns 1 | flags when disabled.
        // PR_SET_THP_DISABLE takes the flags as its third argument.
        fm_assert(prctl(PR_SET_THP_DISABLE, saved_thp_disable & 1, saved_thp_disable & ~1, 0, 0) == 0);
    }
    else
        fm_assert(errno == EINVAL);
#endif
    test_superpages_of_free_extents<false>();
    test_superpages_of_free_extents<true>();
    test_decommitted_free_extents<single_threaded, false>();
    test_decommitted_free_extents<single_threaded, true>();
    test_decommitted_free_extents<multi_threaded, false>();
    test_decommitted_free_extents<multi_threaded, true>();
    test_reused_free_memory_postpones_decommitting<single_threaded>();
    test_reused_free_memory_postpones_decommitting<multi_threaded>();
    test_automatic_decommitting<single_threaded, slab::decommit_policy::none, true>();
    test_automatic_decommitting<multi_threaded, slab::decommit_policy::none, true>();
    test_automatic_decommitting<single_threaded, slab::decommit_policy::freed_byte_threshold, true>();
    test_automatic_decommitting<single_threaded, slab::decommit_policy::freed_byte_threshold, false>();
    test_automatic_decommitting<multi_threaded, slab::decommit_policy::freed_byte_threshold, false>();
    test_decommit_pass_from_high_to_low_watermark<single_threaded>();
    test_decommit_pass_from_high_to_low_watermark<multi_threaded>();
    test_merged_extent_counting_only_committed_bytes<single_threaded>();
    test_merged_extent_counting_only_committed_bytes<multi_threaded>();
    test_decommit_delay_in_passes<single_threaded, 0>();
    test_decommit_delay_in_passes<single_threaded, 3>();
    test_decommit_delay_in_passes<multi_threaded, 3>();
    test_pass_limited_to_minimum_committed_free_bytes<false>();
    test_pass_limited_to_minimum_committed_free_bytes<true>();
    test_committed_free_extent_preferred<false>();
    test_committed_free_extent_preferred<true>();
    test_reused_older_free_extents_not_postponing_decommitting<single_threaded>();
    test_reused_older_free_extents_not_postponing_decommitting<multi_threaded>();
    test_slabs_given_back_by_merge_decommitted<multi_threaded>();
    {
        constexpr auto threshold = slab::decommit_policy::freed_byte_threshold;
        constexpr auto watermarks = slab::decommit_policy::committed_free_byte_watermarks;
        constexpr u32 no_superpages = slab::tunables::no_superpages;
        test_random_arrays_with_frequent_automatic_decommitting<single_threaded, no_superpages, false, threshold>();
        test_random_arrays_with_frequent_automatic_decommitting<multi_threaded, 1 << 20, false, threshold>();
        test_random_arrays_with_frequent_automatic_decommitting<single_threaded, 1 << 20, true, threshold>();
        test_random_arrays_with_frequent_automatic_decommitting<single_threaded, no_superpages, false, watermarks>();
        test_random_arrays_with_frequent_automatic_decommitting<multi_threaded, 1 << 20, false, watermarks>();
        test_random_arrays_with_frequent_automatic_decommitting<single_threaded, 32 << 20, true, watermarks>();
        test_random_arrays_with_frequent_automatic_decommitting<single_threaded, 32 << 20, true, watermarks, true>();
        test_random_arrays_with_frequent_automatic_decommitting<multi_threaded, 1 << 20, false, threshold, true>();
    }
    test_arrays_above_largest_slab();
}

} // namespace floormat
