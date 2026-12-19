#include "app.hpp"
#include "compat/virtual-memory.hpp"
#include "compat/start-lifetime-as.hpp"
#include "compat/assert.hpp"
#include <cstring>
#include <utility>
#include <cr/ArrayView.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#ifdef __linux__
#include <cstdio>
#endif
#endif

namespace floormat {

namespace {

#ifdef _WIN32
bool is_committed(const void* p)
{
    MEMORY_BASIC_INFORMATION info;
    fm_assert(VirtualQuery(p, &info, sizeof info) == sizeof info);
    fm_assert(info.State == MEM_COMMIT || info.State == MEM_RESERVE);
    return info.State == MEM_COMMIT;
}
#else
bool is_resident(const void* p)
{
#ifdef __linux__
    unsigned char residency;
#else
    char residency;
#endif
    fm_assert(mincore(const_cast<void*>(p), virtual_memory::page_size(), &residency) == 0);
    return residency & 1;
}
#endif

#ifdef __linux__
bool is_within_one_mapping(const void* p, usize bytes)
{
    const auto first = (unsigned long)p, last = first + bytes - 1;
    std::FILE* const f = std::fopen("/proc/self/maps", "r");
    fm_assert(f);
    char line[4096];
    unsigned long start = 0, end = 0;
    bool is_first_mapped = false;
    while (!is_first_mapped && std::fgets(line, sizeof line, f))
        is_first_mapped = std::sscanf(line, "%lx-%lx", &start, &end) == 2 && start <= first && first < end;
    std::fclose(f);
    fm_assert(is_first_mapped);
    return last < end;
}

bool is_commit_charged(const void* p)
{
    const auto address = (unsigned long)p;
    std::FILE* const f = std::fopen("/proc/self/smaps", "r");
    fm_assert(f);
    char line[4096];
    unsigned long start = 0, end = 0;
    bool is_in_mapping = false, is_flags_line_read = false, is_charged = false;
    while (!is_flags_line_read && std::fgets(line, sizeof line, f))
    {
        if (std::sscanf(line, "%lx-%lx", &start, &end) == 2)
            is_in_mapping = start <= address && address < end;
        else if (is_in_mapping && std::strncmp(line, "VmFlags:", 8) == 0)
        {
            is_charged = std::strstr(line, " ac") != nullptr;
            is_flags_line_read = true;
        }
    }
    std::fclose(f);
    fm_assert(is_flags_line_read);
    return is_charged;
}
#endif

void test_decommit()
{
    const auto page = virtual_memory::page_size();
    auto m = virtual_memory{};
    m.reserve(4*page);
    m.commit(0, 4*page);
    char* const p = m.data();
    p[0] = 17;
    p[page] = 29;
    p[2*page - 1] = 41;
    p[3*page - 1] = 53;
    p[3*page] = 67;
    m.decommit(page, 2*page);
    m.decommit(0, 0);
#ifdef _WIN32
    fm_assert(is_committed(p) && !is_committed(p + page) && !is_committed(p + 2*page) && is_committed(p + 3*page));
#else
    fm_assert(is_resident(p) && !is_resident(p + page) && !is_resident(p + 2*page) && is_resident(p + 3*page));
#endif
#ifdef __linux__
    if (virtual_memory::is_mapping_replaced_by_decommit())
        fm_assert(is_commit_charged(p) && !is_commit_charged(p + page));
    else
        fm_assert(is_within_one_mapping(p, 4*page));
#endif
    m.commit(page, 2*page);
    for (usize i = page; i < 3*page; i++)
        fm_assert(p[i] == 0);
    fm_assert(p[0] == 17 && p[3*page] == 67);

    m.decommit(3*page, page);
#ifdef _WIN32
    fm_assert(is_committed(p + 2*page) && !is_committed(p + 3*page));
#endif
    m.commit(3*page, page);
    fm_assert(p[3*page] == 0 && p[0] == 17);
    p[4*page - 1] = 71;
    m.decommit(0, 4*page);
    m.commit(0, 4*page);
    p[page] = 73;
    fm_assert(p[0] == 0 && p[4*page - 1] == 0 && p[page] == 73);
}

void test_decommit_lazily()
{
    const auto page = virtual_memory::page_size();
    const bool is_lazy = virtual_memory::is_lazy_decommit_supported();
    auto m = virtual_memory{};
    m.reserve(4*page);
    m.commit(0, 4*page);
    char* const p = m.data();
    std::memset(p, 83, 4*page);
    m.decommit_lazily(page, 2*page);
    m.decommit_lazily(0, 0);
#ifdef __linux__
    if (is_lazy)
        fm_assert(is_within_one_mapping(p, 4*page));
#endif
    if (!is_lazy)
        m.commit(page, 2*page);
    for (usize i = page; i < 3*page; i++)
        fm_assert(p[i] == 0 || is_lazy && p[i] == 83);
    fm_assert(p[0] == 83 && p[page - 1] == 83 && p[3*page] == 83 && p[4*page - 1] == 83);
    p[page] = 89;
    p[3*page - 1] = 97;
    fm_assert(p[page] == 89 && p[3*page - 1] == 97);
    fm_assert(p[page + 1] == 0 || is_lazy && p[page + 1] == 83);
}

#if defined __linux__ && __SIZEOF_POINTER__ == 8
void test_decommit_lazily_over_2_gib()
{
    // Without lazy decommit, 4 GiB may exceed the system's commit limit.
    if (!virtual_memory::is_lazy_decommit_supported())
        return;
    const auto page = virtual_memory::page_size();
    constexpr usize gib = usize{1} << 30;
    auto m = virtual_memory{};
    m.reserve(4*gib);
    m.commit(0, 4*gib);
    char* const p = m.data();
    const virtual_memory::page_range ranges[] = {
        {page, gib - 2*page}, {gib, 2*gib}, {3*gib + page, gib - 2*page},
    };
    const usize kept_offsets[] = {0, gib - page, 3*gib, 4*gib - page};
    for (const usize offset : kept_offsets)
        p[offset] = 101;
    for (const auto [offset, bytes] : ranges)
        p[offset] = p[offset + bytes - 1] = 103;
    m.decommit_lazily(ranges);
    for (const usize offset : kept_offsets)
        fm_assert(p[offset] == 101);
    for (const auto [offset, bytes] : ranges)
    {
        fm_assert(p[offset] == 0 || p[offset] == 103);
        fm_assert(p[offset + bytes - 1] == 0 || p[offset + bytes - 1] == 103);
        p[offset] = 107;
        fm_assert(p[offset] == 107);
    }
}
#endif

void test_start_lifetime_as_array()
{
    const auto page = virtual_memory::page_size();
    auto m = virtual_memory{};
    m.reserve(page);
    m.commit(0, page);
    const auto n = page / 8;
    constexpr u64 first_word = 0x9e3779b97f4a7c15, last_word = 0xc2b2ae3d27d4eb4f;
    std::memcpy(m.data(), &first_word, sizeof first_word);
    std::memcpy(m.data() + page - sizeof last_word, &last_word, sizeof last_word);
    u64* const words = start_lifetime_as_array<u64>(m.data(), n);
    fm_assert(words[0] == first_word && words[n - 1] == last_word);
    for (usize i = 1; i < n - 1; i++)
        fm_assert(words[i] == 0);
    words[1] = 0x94d049bb133111eb;
    fm_assert(words[1] == 0x94d049bb133111eb);
    fm_assert(static_cast<void*>(start_lifetime_as_array<u64>(m.data() + 8, 0)) == m.data() + 8);
}

void test_map_pages()
{
    const auto page = virtual_memory::page_size();
    const usize alignments[] = {16, page, 2 * page, 32 * page};
    const usize sizes[] = {1, page - 1, page + 1};
    for (const usize alignment : alignments)
        for (const usize bytes : sizes)
        {
            char* const p = virtual_memory::map_pages(bytes, alignment);
            fm_assert((uptr)p % alignment == 0);
            std::memset(p, 91, bytes);
            fm_assert(p[0] == 91 && p[bytes - 1] == 91);
            virtual_memory::unmap_pages(p, bytes);
        }
}

} // namespace

void Test::test_virtual_memory()
{
    const auto page = virtual_memory::page_size();
    fm_assert(page >= 4096 && (page & (page - 1)) == 0);

    auto m = virtual_memory{};
    fm_assert(!m.data() && m.size() == 0);
    m.reserve(3*page + 1);
    fm_assert(m.data() && m.size() == 4*page);

    const auto n = m.size();
    m.commit(0, 10);
    m.commit(n - 10, 10);
    char* const p = m.data();
    p[0] = 17;
    p[page - 1] = 29;
    p[n - page] = 41;
    p[n - 1] = 53;
    m.commit(0, 2*page);
    p[2*page - 1] = 67;
    fm_assert(p[0] == 17 && p[page - 1] == 29 && p[2*page - 1] == 67);
    fm_assert(p[n - page] == 41 && p[n - 1] == 53);

    auto m2 = std::move(m);
    fm_assert(!m.data() && m.size() == 0);
    fm_assert(m2.data() == p && m2.size() == n);
    fm_assert(p[n - 1] == 53);

    m2.reserve(page);
    fm_assert(m2.size() == page);
    m2.commit(0, page);
    m2.data()[page - 1] = 79;
    fm_assert(m2.data()[page - 1] == 79);

    test_decommit();
    test_decommit_lazily();
#if defined __linux__ && __SIZEOF_POINTER__ == 8
    test_decommit_lazily_over_2_gib();
#endif
    test_start_lifetime_as_array();
    test_map_pages();
}

} // namespace floormat
