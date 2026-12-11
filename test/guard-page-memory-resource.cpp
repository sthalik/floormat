#include "app.hpp"
#include "compat/guard-page-memory-resource.hpp"
#include "compat/assert.hpp"
#include "compat/stl/thread.hpp"
#include "compat/virtual-memory.hpp"
#include <array>
#include <latch>
#include <memory_resource>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <unistd.h>
#include <sys/mman.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
#endif

namespace floormat {

namespace {

constexpr usize max_alignment = guard_page_memory_resource::max_alignment;
// The resource keeps each buffer's size, alignment and owner in the bytes before it.
constexpr usize header_bytes = 16;
static_assert(!std::is_base_of_v<std::pmr::memory_resource, guard_page_memory_resource>);

usize round_up(usize x, usize alignment) { return (x + alignment - 1) & ~(alignment - 1); }

#if fm_ASAN
bool is_poisoned(const void* p) { return __asan_address_is_poisoned(p) != 0; }
#endif

bool is_unmapped(const void* p)
{
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info;
    fm_assert(VirtualQuery(p, &info, sizeof info) == sizeof info);
    return info.State == MEM_FREE;
#elifdef __APPLE__
    // Darwin's mincore() also succeeds for unmapped pages.
    mach_vm_address_t addr = (uptr)p;
    mach_vm_size_t size;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t info_count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    const auto ret = mach_vm_region(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &info_count, &object);
    if (object != MACH_PORT_NULL)
        fm_assert(mach_port_deallocate(mach_task_self(), object) == KERN_SUCCESS);
    fm_assert(ret == KERN_SUCCESS || ret == KERN_INVALID_ADDRESS);
    return ret == KERN_INVALID_ADDRESS || addr > (uptr)p;
#else
    const usize page = virtual_memory::page_size();
#ifdef __linux__
    unsigned char residency;
#else
    char residency;
#endif
    return mincore((void*)((uptr)p & ~(uptr)(page - 1)), page, &residency) != 0 && errno == ENOMEM;
#endif
}

#ifndef _WIN32
bool is_readable(const void* p)
{
    int fds[2];
    fm_assert(pipe(fds) == 0);
    const auto num_written = write(fds[1], p, 1);
    fm_assert(num_written == 1 || errno == EFAULT);
    close(fds[0]);
    close(fds[1]);
    return num_written == 1;
}
#endif

void test_buffer_placement(guard_page_memory_resource& r, usize size, usize alignment)
{
    const usize page = virtual_memory::page_size();
    const usize page_bytes = alignment > page ? alignment : page;
    char* const p = static_cast<char*>(r.allocate(size, alignment));
    char* const end = p + size;
    [[maybe_unused]] char* const pages_start = p - (uptr)p % page_bytes;
    char* const pages_end = (char*)round_up((uptr)end, page_bytes);
    const usize tail = round_up(size, alignment) - size;
    fm_assert((uptr)p % alignment == 0 && (usize)(pages_end - end) == tail);
    fm_assert(!is_unmapped(p) && !is_unmapped(end - 1));
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info;
    fm_assert(VirtualQuery(p, &info, sizeof info) == sizeof info);
    fm_assert(info.State == MEM_COMMIT && (char*)info.BaseAddress + info.RegionSize == pages_end);
    fm_assert((uptr)info.AllocationBase % 65536 == 0 && (char*)info.AllocationBase <= pages_start);
    void* const allocation_base = info.AllocationBase;
    fm_assert(VirtualQuery(pages_end, &info, sizeof info) == sizeof info);
    fm_assert(info.State == MEM_RESERVE && info.AllocationBase == allocation_base && info.RegionSize >= page);
#else
    fm_assert(!is_unmapped(pages_end) && !is_readable(pages_end));
#endif
#if fm_ASAN
    fm_assert(!__asan_region_is_poisoned(p, size) && is_poisoned(p - header_bytes));
    char* const granule_start = p - (uptr)p % 8;
    if (granule_start > pages_start)
        fm_assert(is_poisoned(pages_start) && is_poisoned(granule_start - 1));
    if (tail)
        fm_assert(is_poisoned(end) && is_poisoned(pages_end - 1));
#endif
    for (usize i = 0; i < size; i++)
        p[i] = (char)(i * 31 + alignment);
    for (usize i = 0; i < size; i++)
        fm_assert(p[i] == (char)(i * 31 + alignment));
    r.deallocate(p, size, alignment);
    fm_assert(is_unmapped(p - header_bytes) && is_unmapped(p) && is_unmapped(end - 1) && is_unmapped(pages_end));
#if fm_ASAN
    char* const first = p - header_bytes < pages_start ? p - header_bytes : pages_start;
    fm_assert(!__asan_region_is_poisoned(first, (usize)(pages_end - first)));
#endif
}

void test_alignments_and_sizes()
{
    const usize page = virtual_memory::page_size();
    guard_page_memory_resource r;
    for (usize a = 1; a <= max_alignment; a *= 2)
    {
        const usize sizes[] = { a, 7 * a, 5 * a + 1, 2 * page + a / 2 + 3 };
        for (usize size : sizes)
            test_buffer_placement(r, size, a);
    }
    void* const p = r.allocate(0, 16);
    fm_assert(p && (uptr)p % 16 == 0 && r.num_allocated_buffers() == 1);
    r.deallocate(p, 0, 16);
    fm_assert(r.num_allocated_buffers() == 0);
}

void test_buffer_offsets_in_pages()
{
    const usize page = virtual_memory::page_size();
    guard_page_memory_resource r;
    // The buffers start 0, 8, 15, 16 and 0 bytes into their pages. Only the fourth has room for the header there.
    test_buffer_placement(r, 3 * page, 16);
    test_buffer_placement(r, page - 8, 8);
    test_buffer_placement(r, 2 * page - 15, 1);
    test_buffer_placement(r, page - 16, 16);
    if (max_alignment > page)
        test_buffer_placement(r, max_alignment + 1, max_alignment);
    fm_assert(r.num_allocated_buffers() == 0);
}

void test_two_live_buffers()
{
    const usize page = virtual_memory::page_size();
    guard_page_memory_resource r;
    char* const a = static_cast<char*>(r.allocate(24, 8));
    char* const b = static_cast<char*>(r.allocate(24, 8));
    fm_assert((uptr)a / page != (uptr)b / page && r.num_allocated_buffers() == 2);
    for (u32 i = 0; i < 24; i++)
    {
        a[i] = (char)(i * 7 + 3);
        b[i] = (char)(i * 11 + 5);
    }
    r.deallocate(a, 24, 8);
    fm_assert(r.num_allocated_buffers() == 1 && is_unmapped(a));
    for (u32 i = 0; i < 24; i++)
        fm_assert(b[i] == (char)(i * 11 + 5));
#if fm_ASAN
    fm_assert(!__asan_region_is_poisoned(b, 24));
#endif
    r.deallocate(b, 24, 8);
    fm_assert(r.num_allocated_buffers() == 0);
}

void test_many_buffers()
{
    constexpr u32 num_buffers = 2000;
    guard_page_memory_resource r;
    char* p[num_buffers];
    auto size_of = [](u32 i) { return (usize)(1 + i * 37 % 5003); };
    auto alignment_of = [](u32 i) { return usize{1} << i % 14; };
    for (u32 round = 0; round < 2; round++)
    {
        for (u32 i = 0; i < num_buffers; i++)
        {
            p[i] = static_cast<char*>(r.allocate(size_of(i), alignment_of(i)));
            fm_assert((uptr)p[i] % alignment_of(i) == 0);
            p[i][0] = (char)(i + round);
            p[i][size_of(i) - 1] = (char)(i * 3 + round);
        }
        fm_assert(r.num_allocated_buffers() == num_buffers);
        for (u32 k = 0; k < num_buffers; k++)
        {
            const u32 i = k * 7919 % num_buffers;
            fm_assert(p[i][0] == (char)(i + round) && p[i][size_of(i) - 1] == (char)(i * 3 + round));
            r.deallocate(p[i], size_of(i), alignment_of(i));
        }
        fm_assert(r.num_allocated_buffers() == 0);
    }
}

void test_two_objects_in_turn()
{
    constexpr u32 num_rounds = 100;
    guard_page_memory_resource r1, r2;
    u32 num_same_address = 0;
    for (u32 i = 0; i < num_rounds; i++)
    {
        void* const a = r1.allocate(64, 16);
        r1.deallocate(a, 64, 16);
        void* const b = r2.allocate(64, 16);
        r2.deallocate(b, 64, 16);
        num_same_address += a == b;
    }
    // On 32-bit, both objects get one address by chance. Generators seeded alike would give it every time.
    fm_assert(num_same_address < num_rounds / 2);
    fm_assert(r1.num_allocated_buffers() == 0 && r2.num_allocated_buffers() == 0);
}

void test_allocating_threads()
{
    constexpr u32 num_threads = 4, num_buffers_per_thread = 256;
    guard_page_memory_resource r;
    std::latch start_gun{num_threads};
    std::array<std::thread, num_threads> threads;
    for (u32 t = 0; t < num_threads; t++)
        threads[t] = std::thread{[&, t] {
            start_gun.arrive_and_wait();
            char* p[num_buffers_per_thread];
            for (u32 i = 0; i < num_buffers_per_thread; i++)
            {
                p[i] = static_cast<char*>(r.allocate(48, 16));
                p[i][47] = (char)(t * num_buffers_per_thread + i);
            }
            for (u32 i = 0; i < num_buffers_per_thread; i++)
            {
                fm_assert(p[i][47] == (char)(t * num_buffers_per_thread + i));
                r.deallocate(p[i], 48, 16);
            }
        }};
    for (u32 t = 0; t < num_threads; t++)
        threads[t].join();
    fm_assert(r.num_allocated_buffers() == 0);
}

[[maybe_unused]] void test_deallocating_twice_after_address_reuse()
{
    const usize page = virtual_memory::page_size();
    guard_page_memory_resource r;
    char* const p = static_cast<char*>(r.allocate(100, 16));
    char* const start = p - (uptr)p % page;
    r.deallocate(p, 100, 16);
#ifdef _WIN32
    void* const other = VirtualAlloc(start, page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* const other = mmap(start, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    fm_assert(other == start);
    r.deallocate(p, 100, 16);
}

[[maybe_unused]] void test_deallocating_with_wrong_size()
{
    guard_page_memory_resource r;
    void* const p = r.allocate(100, 16);
    r.deallocate(p, 4196, 16);
}

} // namespace

void Test::test_guard_page_writing_past_buffer_end()
{
    guard_page_memory_resource r;
    auto* const p = static_cast<volatile char*>(r.allocate(100, 4));
    p[100] = 1;
}

void Test::test_guard_page_memory_resource()
{
    test_alignments_and_sizes();
    test_buffer_offsets_in_pages();
    test_two_live_buffers();
    test_many_buffers();
    test_two_objects_in_turn();
    //test_deallocating_twice_after_address_reuse(); // expected to abort
    //test_deallocating_with_wrong_size(); // expected to abort
}

void Test::test_guard_page_memory_resource_threads()
{
    test_allocating_threads();
}

} // namespace floormat
