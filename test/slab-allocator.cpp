#include "app.hpp"
#include "compat/heap-array.inl"
#include "compat/slab-allocator.inl"
#include "compat/slab-allocator-std.hpp"
#include "slab-allocator-common.hpp"
#include "compat/superpage.hpp"
#include "compat/virtual-memory.hpp"
#include <algorithm>
#include <functional>
#include <initializer_list>
#include <list>
#include <memory>
#include <memory_resource>
#include <type_traits>
#include <new>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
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
#include <cstdio>
#include <cstring>
#endif
#endif

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

constexpr slab::tunables without_guard_pages_or_superpages(slab::thread_model thread_model)
{
    return {.max_first_slab_bytes = 64 << 10,
            .bytes_until_superpages = slab::tunables::no_superpages, .thread_model = thread_model,
            .buffer_source = slab::buffer_source::slabs};
}

template<typename R, usize Size, usize Align>
concept has_num_committed_slabs = requires (R& r) { r.template num_committed_slabs<Size, Align>(); };
template<typename R, usize Size, usize Align>
concept can_allocate = requires (R& r) { r.template allocate<Size, Align>(); };
template<typename R, usize Align>
concept can_allocate_array = requires (R& r, usize bytes) { r.template allocate_array<Align>(bytes); };
template<typename A, typename T>
concept can_destroy = requires (const A& a, T* p) { a.destroy(p); };
template<typename A>
concept can_allocate_object = requires (const A& a) { a.allocate(); };
template<typename A>
concept can_count_committed_slabs = requires (const A& a) { a.num_committed_slabs(); };

static_assert(LockC<slab::detail::null_mutex>);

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

void check_large_page_backing(const void* p)
{
    fm_assert(is_large_page(p) || !slab::detail::is_large_page_commit_enabled());
}
#endif

// Returns true when the page holding p, which the caller has written, is committed.
// Linux may keep decommitted pages accessible, so this tests whether the page is resident.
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

void check_buffers(ArrayView<char* const> buffers, u32 bytes)
{
    Array<uptr> addresses{NoInit, buffers.size()};
    for (u32 i = 0; i < buffers.size(); i++)
    {
        fm_assert(buffers[i] && (uptr)buffers[i] % 16 == 0);
        addresses[i] = (uptr)buffers[i];
    }
    std::sort(addresses.begin(), addresses.end());
    for (u32 i = 1; i < addresses.size(); i++)
        fm_assert(addresses[i - 1] + bytes <= addresses[i]);
}

struct tag_size_classes;
struct tag_ascending_order;
struct tag_slab_boundary;
struct tag_freed_subset;
struct tag_pool_keeps_one_empty_slab;
struct tag_pool_keeps_empty_slabs_until_arena_grows;
struct tag_pool_shared_by_rounded_size;
struct tag_alignment_and_large_types;
struct tag_construct_and_destroy;
struct tag_poisoning;
struct tag_slabs_sharing_words;
struct tag_nonfull_slab_bitmap_growth;
struct tag_freed_subset_after_header_growth;
struct tag_slabs_of_two_pools;
struct tag_boundary_inside_unit;
struct tag_aligned_pools;
struct tag_merge_of_several_slabs;
struct tag_far_below_lowest_nonfull_slab;
struct tag_one_word_and_4096_buffers;
struct tag_large_buffers;
struct tag_resource_objects;
struct tag_arena_base_alignment;
struct tag_bytes_until_superpages;
struct tag_commits_past_bytes_until_superpages;
struct tag_arena_without_huge_pages_below_bytes_until_superpages;
struct tag_threads_creating_slabs_past_bytes_until_superpages;
struct tag_small_reservation_filled_to_last_slab;
struct tag_superpages_without_lock_memory_privilege;
struct tag_allocator_and_resource;
struct tag_std_allocator;
struct tag_std_containers;
struct tag_destroying_after_lock_free_deallocation;
struct tag_aligned_8_kib;
struct tag_guard_pages;
struct tag_operator_new;
struct tag_operator_new_large_buffers;
struct tag_64_byte_alignment;
struct tag_slab_given_back_to_pool_of_other_size;
struct tag_freed_extent_merging_with_both_neighbours;
struct tag_slab_index_reused_with_other_extent;
struct tag_rest_below_4_kib_staying_inside_slab;
struct tag_4096_aligned_pool_taking_padding_from_free_extent;
struct tag_8192_aligned_pool_leaving_front_of_free_extent;
struct tag_free_extents_staying_in_their_resource;
struct tag_arrays_at_size_class_boundaries;
struct tag_arrays_of_two_sizes_sharing_pool;
struct tag_freed_array_extent_merging_and_serving_slab;
struct tag_vector_growth_keeping_elements;
struct tag_arena_counting_allocated_array_extents;
struct tag_array_extent_pending_until_next_extent;
struct tag_free_extent_of_more_than_4_mib;
struct tag_2_mib_array_at_8192_alignment;
struct tag_arrays_above_largest_slab;
struct tag_freed_1_mib_array_extent_reused;
struct tag_pools_of_types_with_one_rounded_size;
struct tag_pool_per_type_index_used_by_second_resource;
struct tag_std_allocator_objects_at_each_bitmap_word_count;
struct tag_arrays_of_each_size_class_through_std_allocator;
struct tag_pools_taking_back_their_given_back_slabs;
struct tag_64_byte_pool_slab_after_48_byte_pool_slab;
struct tag_given_back_slabs_reused;
struct tag_free_extent_ending_at_bump_offset_extended;
struct tag_slabs_of_pool_that_stopped_allocating_reused;
struct tag_one_array_per_size_class_reusing_one_slab;
struct tag_array_extent_freed_twice;
struct tag_buffer_freed_twice;
struct tag_buffer_freed_again_after_merge;
struct tag_uncoalesced_array_extents_fitting_behind_list_head;
struct tag_pool_pointer_pages_committed_as_size_classes_get_used;
struct tag_pools_without_slabs_reserving_no_memory;
struct tag_emptied_slabs_reused_by_arrays;

// Returns true when the default tunables put num_buffers buffer_bytes-byte buffers in a slab_bytes-byte slab.
constexpr bool has_slab_size(u32 buffer_bytes, u32 num_buffers, u32 slab_bytes)
{
    const slab::detail::pool_constants P{buffer_bytes, 16, slab::tunables{}};
    return P.buffer_bytes == buffer_bytes && P.num_buffers_per_slab == num_buffers && P.slab_bytes == slab_bytes;
}

static_assert(has_slab_size(16, 4096, 65536));
static_assert(has_slab_size(48, 1365, 65520));
static_assert(has_slab_size(6000, 10, 60000));
static_assert(has_slab_size(7184, 9, 64656));
static_assert(has_slab_size(40960, 1, 40960));
static_assert(has_slab_size(65536, 1, 65536));
static_assert(slab::detail::pool_constants{7172, 4, slab::tunables{}}.buffer_bytes == 7184);
static_assert(slab::detail::pool_constants{48, 16, slab::tunables{}}.num_bitmap_words_per_slab == 32);
static_assert(slab::detail::pool_constants{6000, 16, slab::tunables{}}.num_bitmap_words_per_slab == 1);
static_assert(slab::detail::pool_constants{1, 1, slab::tunables{}}.buffer_bytes == 16);
static_assert(slab::detail::pool_constants{1, 1, slab::tunables{}}.max_slabs == (sizeof(void*) == 8 ? 1048575 : 4096));
static_assert(slab::detail::pool_constants{1, 1, slab::tunables{.max_first_slab_bytes = 8 << 10}}.max_slabs ==
              (sizeof(void*) == 8 ? 1048576 : 4096));

using default_resource = slab::memory_resource<tag_size_classes>;
static_assert(default_resource::size_class_index(1, 1) == default_resource::size_class_index(16, 16));
static_assert(default_resource::size_class_index(32, 32) != default_resource::size_class_index(32, 16));
static_assert(default_resource::size_class_index(65536, 8192) < default_resource::num_size_classes);
static_assert(default_resource::size_class_index(65537, 16) == (u32)-1);
static_assert(can_allocate<default_resource, 16, 8192> && !can_allocate<default_resource, 16, 16384>);
static_assert(!can_allocate<default_resource, 16, 0> && !can_allocate<default_resource, 16, 3>);
static_assert(can_allocate_array<default_resource, 8192> && !can_allocate_array<default_resource, 16384>);
static_assert(!can_allocate_array<default_resource, 0> && !can_allocate_array<default_resource, 3>);
static_assert(!std::is_base_of_v<std::pmr::memory_resource, default_resource>);

// std::vector allows an incomplete element type, which slab::std_allocator must support.
struct self_referential_node
{
    std::vector<self_referential_node, slab::std_allocator<self_referential_node, default_resource>> children;
};

struct same_size_a { u64 x[6]; };
struct same_size_b { u64 y[6]; };
template<u32 I> struct distinct_16_byte_object { u64 words[2]; };
struct alignas(64) aligned_object { char bytes[80]; };
struct alignas(64) object_aligned_64 { char bytes[192]; };
struct alignas(4096) object_aligned_4096 { char bytes[4096]; };
struct alignas(8192) object_aligned_8192 { char bytes[3 * 8192]; };
struct alignas(8192) aligned_8_kib_object { char bytes[8192]; };
struct alignas(8192) large_aligned_object { char bytes[65536 + 8192]; };
static_assert(can_allocate_object<slab::allocator<object_aligned_8192, default_resource>>);

#ifndef _WIN32
// Clang and MSVC reject alignas above 8192 on Windows.
struct alignas(16384) object_aligned_16384 { char bytes[16384]; };
static_assert(!can_allocate_object<slab::allocator<object_aligned_16384, default_resource>>);
static_assert(!can_destroy<slab::allocator<object_aligned_16384, default_resource>, object_aligned_16384>);
#endif

struct product_or_sum
{
    u32 value;
    product_or_sum(u32 a, u32 b) noexcept;
    product_or_sum(std::initializer_list<u32> list) noexcept;
};

product_or_sum::product_or_sum(u32 a, u32 b) noexcept: value{a * b} {}

product_or_sum::product_or_sum(std::initializer_list<u32> list) noexcept: value{0}
{
    for (u32 x : list)
        value += x;
}

struct throwing_constructor
{
    u64 values[4];
    explicit throwing_constructor(u32 x);
};

throwing_constructor::throwing_constructor(u32 x): values{x, x, x, x}
{
    if (x == 13)
        throw x;
}

struct throwing_destructor
{
    u64 values[4];
    ~throwing_destructor() noexcept(false);
};

throwing_destructor::~throwing_destructor() noexcept(false)
{
    if (values[0] == 19)
        throw values[0];
}

void test_ascending_order()
{
    using R = slab::memory_resource<tag_ascending_order, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<24>, R> a{&r};
    constexpr u32 n = 37;
    char* p[n];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    check_buffers(p, 24);
    a.deallocate(p[29]);
    a.deallocate(p[3]);
    a.deallocate(p[17]);
    fm_assert(a.num_allocated_buffers() == n - 3);
    char* const q[] = {allocate_bytes(a), allocate_bytes(a), allocate_bytes(a)};
    fm_assert(q[0] == p[3] && q[1] == p[17] && q[2] == p[29]);
    p[3] = q[0];
    p[17] = q[1];
    p[29] = q[2];
    check_buffers(p, 24);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_slab_boundary()
{
    using R = slab::memory_resource<tag_slab_boundary, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    constexpr u32 per_slab = 1365, n = 2 * per_slab;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    a.deallocate(p[per_slab]);
    a.deallocate(p[per_slab - 1]);
    fm_assert(a.num_allocated_buffers() == n - 2);
    p[per_slab - 1] = allocate_bytes(a);
    p[per_slab] = allocate_bytes(a);
    check_buffers(p, 48);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_freed_subset()
{
    using R = slab::memory_resource<tag_freed_subset, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<24>, R> a{&r};
    constexpr u32 n = 5000;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }

    Array<u32> freed{NoInit, n}, order{NoInit, n};
    u32 num_freed = 0;
    u64 x = 0x2545f4914f6cdd1d;
    for (u32 i = 0; i < n; i++)
    {
        x = x * 6364136223846793005 + 1442695040888963407;
        if ((x >> 62) == 0)
            freed[num_freed++] = i;
    }
    fm_assert(num_freed > 1000 && num_freed < 1500);
    for (u32 k = 0; k < num_freed; k++)
        order[k] = freed[k];
    shuffle(order.prefix(num_freed), x);
    for (u32 k = 0; k < num_freed; k++)
        a.deallocate(p[order[k]]);
    fm_assert(a.num_allocated_buffers() == n - num_freed);
    for (u32 k = 0; k < num_freed; k++)
        p[freed[k]] = allocate_bytes(a);
    check_buffers(p, 24);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_pool_keeps_one_empty_slab()
{
    using R = slab::memory_resource<tag_pool_keeps_one_empty_slab, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr u32 per_slab = 64, n = 3 * per_slab;
    char* p[n + 1];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == 3);
    for (u32 k = 0; k < 3; k++)
    {
        for (u32 i = k * per_slab; i < (k + 1) * per_slab; i++)
            a.deallocate(p[i]);
        fm_assert(a.num_committed_slabs() == (k == 0 ? 3 : 3 - k));
    }
    for (u32 i = 0; i <= per_slab; i++)
        p[i] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == 2);
    for (u32 i = 0; i <= per_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_committed_slabs() == 1);
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_pool_keeps_empty_slabs_until_arena_grows()
{
    using R = slab::memory_resource<tag_pool_keeps_empty_slabs_until_arena_grows,
                                    slab::tunables{.max_first_slab_bytes = 64 << 10,
                                                   .buffer_source = slab::buffer_source::slabs}>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr u32 n = 3 * 64;
    char* p[n];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    const u32 bump_offset = r.arena().bump_offset;
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_committed_slabs() == 3);
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    void* const q = r.allocate_array<16>(3 << 16);
    fm_assert(a.num_committed_slabs() == 0 && r.arena().bump_offset == bump_offset);
    r.deallocate_array<16>(q, 3 << 16);
    p[0] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);
    a.deallocate(p[0]);
    fm_assert(a.num_allocated_buffers() == 0);
}

#if defined _WIN32 || defined __linux__
void test_given_back_slabs_reused()
{
    using R = slab::memory_resource<tag_given_back_slabs_reused,
                                   without_guard_pages(single_threaded)>;
    constexpr u32 n = 128;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    char* p[n];
    for (char*& x : p)
        x = allocate_bytes(a);
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() <= 1);
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 1024, i);
    }
    check_buffers(p, 1024);
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(has_pattern(p[i], 1024, i));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0);
}
#endif

void test_pool_shared_by_rounded_size()
{
    using R = slab::memory_resource<tag_pool_shared_by_rounded_size, without_pool_per_type(single_threaded)>;
    static_assert(R::size_class_index(40, 1) == R::size_class_index(48, 8) && R::size_class_index(49, 1) != R::size_class_index(48, 8));
    R r;
    const slab::allocator<test_object<40>, R> a{&r};
    const slab::allocator<same_size_a, R> b{&r};
    const slab::allocator<same_size_b, R> c{&r};
    const slab::allocator<test_object<49>, R> d{&r};
    char* const x = allocate_bytes(a);
    char* const y = allocate_bytes(b);
    char* const z = allocate_bytes(c);
    char* const w = allocate_bytes(d);
    fm_assert(a.num_allocated_buffers() == 3 && c.num_allocated_buffers() == 3 && d.num_allocated_buffers() == 1);
    b.deallocate(x);
    a.deallocate(z);
    c.deallocate(y);
    d.deallocate(w);
    fm_assert(a.num_allocated_buffers() == 0 && d.num_allocated_buffers() == 0);
}

void test_alignment_and_large_types()
{
    using R = slab::memory_resource<tag_alignment_and_large_types, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<aligned_object, R> a{&r};
    static_assert(sizeof(aligned_object) == 128);
    char* p[3];
    for (u32 i = 0; i < 3; i++)
    {
        p[i] = allocate_bytes(a);
        fm_assert((uptr)p[i] % 64 == 0);
    }
    for (u32 i = 0; i < 3; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);

    const slab::allocator<test_object<8200>, R> b{&r};
    constexpr u32 per_slab = 7, slab_bytes = 57456;
    static_assert(R::pool_constants<8200, 1>.num_buffers_per_slab == per_slab);
    static_assert(R::pool_constants<8200, 1>.slab_bytes == slab_bytes);
    char* q[per_slab + 1];
    for (u32 i = 0; i <= per_slab; i++)
    {
        q[i] = allocate_bytes(b);
        q[i][0] = (char)(i + 61);
        q[i][8199] = (char)(i + 67);
    }
    check_buffers(q, 8200);
    for (u32 i = 0; i <= per_slab; i++)
    {
        fm_assert(q[i][0] == (char)(i + 61) && q[i][8199] == (char)(i + 67));
        b.deallocate(q[i]);
    }
    fm_assert(b.num_allocated_buffers() == 0);

    const slab::allocator<test_object<65536>, R> c{&r};
    char* const s = allocate_bytes(c);
    char* const t = allocate_bytes(c);
    s[65535] = 71;
    t[0] = 73;
    fm_assert(s[65535] == 71 && t[0] == 73);
    c.deallocate(s);
    c.deallocate(t);
    fm_assert(c.num_allocated_buffers() == 0 && c.num_committed_slabs() == 1);
}

void test_construct_and_destroy()
{
    using R = slab::memory_resource<tag_construct_and_destroy, without_guard_pages(single_threaded)>;
    struct derived_object : product_or_sum {};
    static_assert(can_destroy<slab::allocator<product_or_sum, R>, product_or_sum>);
    static_assert(!can_destroy<slab::allocator<product_or_sum, R>, derived_object>);
    R r;
    const slab::allocator<product_or_sum, R> a{&r};
    static_assert(noexcept(a.construct(3u, 5u)) && noexcept(a.construct_with_braces(3u, 5u)));
    product_or_sum* const x = a.construct(3u, 5u);
    product_or_sum* const y = a.construct_with_braces(3u, 5u);
    fm_assert(x->value == 15 && y->value == 8);
    fm_assert(a.num_allocated_buffers() == 2);
    a.destroy(x);
    a.destroy(y);
    fm_assert(a.num_allocated_buffers() == 0);

    const slab::allocator<throwing_constructor, R> b{&r};
    static_assert(!noexcept(b.construct(1u)) && !noexcept(b.construct_with_braces(1u)));
    void* const first = b.allocate();
    b.deallocate(first);
    u32 thrown = 0;
    try {
        (void)b.construct(13u);
    } catch (u32 value) {
        thrown = value;
    }
    fm_assert(thrown == 13 && b.num_allocated_buffers() == 0);
    thrown = 0;
    try {
        (void)b.construct_with_braces(13u);
    } catch (u32 value) {
        thrown = value;
    }
    fm_assert(thrown == 13 && b.num_allocated_buffers() == 0);
    throwing_constructor* const z = b.construct(7u);
    fm_assert(z->values[3] == 7);
    b.destroy(z);
    fm_assert(b.num_allocated_buffers() == 0);

    const slab::allocator<throwing_destructor, R> c{&r};
    static_assert(!noexcept(c.destroy(nullptr)));
    throwing_destructor* const w = c.construct();
    w->values[0] = 19;
    u64 thrown_by_destructor = 0;
    try {
        c.destroy(w);
    } catch (u64 value) {
        thrown_by_destructor = value;
    }
    fm_assert(thrown_by_destructor == 19 && c.num_allocated_buffers() == 0);
}

void test_poisoning()
{
#if fm_ASAN
    using R = slab::memory_resource<tag_poisoning, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<40>, R> a{&r};
    char* p[3];
    for (u32 i = 0; i < 3; i++)
        p[i] = allocate_bytes(a);
    fm_assert(!is_poisoned(p[0] + 39) && is_poisoned(p[0] + 40) && is_poisoned(p[0] + 47));
    a.deallocate(p[1]);
    fm_assert(is_poisoned(p[1]) && is_poisoned(p[1] + 39));
    fm_assert(!is_poisoned(p[0]) && !is_poisoned(p[0] + 39) && !is_poisoned(p[2]) && !is_poisoned(p[2] + 39));
    p[1] = allocate_bytes(a);
    char* const q = p[1];
    fm_assert(!is_poisoned(q) && !is_poisoned(q + 39) && is_poisoned(q + 40));
    for (u32 i = 0; i < 3; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
#endif
}

void test_slabs_sharing_words()
{
    using R = slab::memory_resource<tag_slabs_sharing_words, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<7168>, R> a{&r};
    constexpr u32 per_slab = 9, slab_bytes = 64512, num_slabs = 18, n = num_slabs * per_slab;
    static_assert(R::pool_constants<7168, 1>.num_buffers_per_slab == per_slab);
    static_assert(R::pool_constants<7168, 1>.slab_bytes == slab_bytes);
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    fm_assert(a.num_committed_slabs() == num_slabs);

    for (u32 slab = 12; slab >= 5; slab--)
        for (u32 k = per_slab; k-- > 1; )
            a.deallocate(p[slab * per_slab + k]);
    fm_assert(a.num_committed_slabs() == num_slabs);
    fm_assert(a.num_allocated_buffers() == n - 8 * (per_slab - 1));
    for (u32 slab = 5; slab <= 12; slab++)
        for (u32 k = 1; k < per_slab; k++)
            p[slab * per_slab + k] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == num_slabs);

    check_buffers(p, 7168);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

template<slab::thread_model Model>
void test_nonfull_slab_bitmap_growth()
{
    using R = slab::memory_resource<tag_nonfull_slab_bitmap_growth, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<32768>, R> a{&r};
    static_assert(R::template pool_constants<32768, 1>.num_buffers_per_slab == 2);
    // A page of the bitmap's lowest level covers 128 MiB of the arena, so these slabs span two of its pages.
    constexpr u32 num_slabs = 2100, n = 2 * num_slabs;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    fm_assert(a.num_committed_slabs() == num_slabs);

    Array<u32> freed{NoInit, num_slabs}, order{NoInit, num_slabs};
    u32 num_freed = 0;
    for (u32 i = 0; i < num_slabs; i++)
        if (i % 7 == 3 || i == num_slabs - 1)
            freed[num_freed++] = 2 * i + 1;
    for (u32 k = 0; k < num_freed; k++)
        order[k] = freed[k];
    shuffle(order.prefix(num_freed), 0x3c6ef372fe94f82b);
    for (u32 k = 0; k < num_freed; k++)
        a.deallocate(p[order[k]]);
    fm_assert(a.num_allocated_buffers() == n - num_freed);
    for (u32 k = 0; k < num_freed; k++)
        p[freed[k]] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == num_slabs);
    check_buffers(p, 32768);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
void test_freed_subset_after_header_growth(u32 n, u32 num_freed)
{
    using R = slab::memory_resource<tag_freed_subset_after_header_growth, without_guard_pages(Model)>;
    R r;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = static_cast<char*>(r.template allocate<1, 1>());
    }

    Array<u32> order{NoInit, n};
    for (u32 i = 0; i < n; i++)
        order[i] = i;
    shuffle(order, 0x2c1b3c6dd9e4f5a7);
    Array<bool> is_freed{ValueInit, n};
    for (u32 k = 0; k < num_freed; k++)
    {
        r.template deallocate<1, 1>(p[order[k]]);
        is_freed[order[k]] = true;
    }
    fm_assert((r.template num_allocated_buffers<1, 1>() == n - num_freed));
    for (u32 i = 0; i < n; i++)
        if (is_freed[i])
            p[i] = static_cast<char*>(r.template allocate<1, 1>());
    check_buffers(p, 1);
    for (u32 i = 0; i < n; i++)
        r.template deallocate<1, 1>(p[i]);
    fm_assert((r.template num_allocated_buffers<1, 1>() == 0));
    fm_assert((r.template num_committed_slabs<1, 1>() == 1));
}

void test_slabs_of_two_pools_end_to_end()
{
    using R = slab::memory_resource<tag_slabs_of_two_pools, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<6000>, R> a{&r};
    const slab::allocator<test_object<7184>, R> b{&r};
    constexpr u32 a_bytes = 6000, a_per_slab = 10, b_bytes = 7184, b_per_slab = 9;
    constexpr u32 n = 2 * (a_per_slab + b_per_slab);
    char* p[n];
    bool is_from_b[n];
    u32 num_allocated = 0;
    for (u32 k = 0; k < 4; k++)
    {
        const bool is_b = k % 2 == 1;
        const u32 per_slab = is_b ? b_per_slab : a_per_slab, bytes = is_b ? b_bytes : a_bytes;
        for (u32 i = 0; i < per_slab; i++)
        {
            char* const q = is_b ? allocate_bytes(b) : allocate_bytes(a);
            write_pattern(q, bytes, num_allocated);
            is_from_b[num_allocated] = is_b;
            p[num_allocated++] = q;
        }
    }
    auto bytes_of = [&](u32 j) { return is_from_b[j] ? b_bytes : a_bytes; };
    auto deallocate_at = [&](u32 j) {
        if (is_from_b[j])
            b.deallocate(p[j]);
        else
            a.deallocate(p[j]);
    };
    for (u32 j = 0; j < n; j++)
        fm_assert(has_pattern(p[j], bytes_of(j), j));

    // Each pair holds the last buffer of a slab and the first of the next one.
    constexpr u32 boundaries[3][2] = {{9, 10}, {18, 19}, {28, 29}};
    deallocate_at(boundaries[0][0]);
    deallocate_at(boundaries[1][1]);
    deallocate_at(boundaries[2][1]);
    for (u32 j : {boundaries[0][1], boundaries[1][0], boundaries[2][0]})
    {
        fm_assert(has_pattern(p[j], bytes_of(j), j));
#if fm_ASAN
        fm_assert(!is_poisoned(p[j]) && !is_poisoned(p[j] + bytes_of(j) - 1));
#endif
    }
    fm_assert(a.num_allocated_buffers() == 2 * a_per_slab - 2 && b.num_allocated_buffers() == 2 * b_per_slab - 1);
    p[boundaries[0][0]] = allocate_bytes(a);
    p[boundaries[1][1]] = allocate_bytes(a);
    p[boundaries[2][1]] = allocate_bytes(b);
    for (u32 j = 0; j < n; j++)
        deallocate_at(j);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
void test_deallocation_at_boundary_inside_unit()
{
    using R = slab::memory_resource<tag_boundary_inside_unit, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    const slab::allocator<test_object<16>, R> b{&r};
    constexpr u32 a_per_slab = 1365, b_per_slab = 4096;
    Array<char*> p{NoInit, a_per_slab + 1}, q{NoInit, b_per_slab};
    for (u32 i = 0; i < a_per_slab; i++)
        p[i] = allocate_bytes(a);
    for (u32 i = 0; i < b_per_slab; i++)
        q[i] = allocate_bytes(b);
    p[a_per_slab] = allocate_bytes(a);

    // b's slab begins in 4 KiB unit 15, where a's slab 0 ends. a's slab 1 begins in unit 31, where b's slab ends.
    a.deallocate(p[a_per_slab - 1]);
    b.deallocate(q[0]);
    b.deallocate(q[b_per_slab - 1]);
    a.deallocate(p[a_per_slab]);
    fm_assert(a.num_allocated_buffers() == a_per_slab - 1 && b.num_allocated_buffers() == b_per_slab - 2);
    p[a_per_slab - 1] = allocate_bytes(a);
    p[a_per_slab] = allocate_bytes(a);
    q[0] = allocate_bytes(b);
    q[b_per_slab - 1] = allocate_bytes(b);
    for (char* x : p)
        a.deallocate(x);
    for (char* x : q)
        b.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<typename T, typename R>
void allocate_aligned_slab(const slab::allocator<T, R>& a, ArrayView<char*> p)
{
    for (u32 i = 0; i < p.size(); i++)
    {
        p[i] = allocate_bytes(a);
        fm_assert((uptr)p[i] % alignof(T) == 0);
    }
}

void test_aligned_pools_after_16_aligned_slab()
{
    using R = slab::memory_resource<tag_aligned_pools, without_guard_pages(single_threaded)>;
    static_assert(R::pool_constants<48, 1>.slab_bytes == 65520 && R::pool_constants<16, 1>.slab_bytes == 65536);
    static_assert(R::pool_constants<192, 64>.num_buffers_per_slab == 341);
    static_assert(R::pool_constants<192, 64>.slab_bytes == 65472);
    static_assert(R::pool_constants<4096, 4096>.num_buffers_per_slab == 16);
    static_assert(R::pool_constants<24576, 8192>.num_buffers_per_slab == 2);
    R r;
    const slab::allocator<test_object<48>, R> s48{&r};
    const slab::allocator<test_object<16>, R> s16{&r};
    const slab::allocator<test_object<6000>, R> s6000{&r};
    const slab::allocator<test_object<7184>, R> s7184{&r};
    const slab::allocator<object_aligned_64, R> a64{&r};
    const slab::allocator<object_aligned_4096, R> a4096{&r};
    const slab::allocator<object_aligned_8192, R> a8192{&r};
    char* const p48 = allocate_bytes(s48);
    char* p64[341];
    allocate_aligned_slab(a64, p64);
    char* const p16 = allocate_bytes(s16);
    char* p4096[16];
    allocate_aligned_slab(a4096, p4096);
    char* const p6000 = allocate_bytes(s6000);
    char* p8192[2];
    allocate_aligned_slab(a8192, p8192);
    char* const p7184 = allocate_bytes(s7184);

    s48.deallocate(p48);
    s16.deallocate(p16);
    s6000.deallocate(p6000);
    s7184.deallocate(p7184);
    for (char* p : p64)
        a64.deallocate(p);
    for (char* p : p4096)
        a4096.deallocate(p);
    for (char* p : p8192)
        a8192.deallocate(p);
    fm_assert(s48.num_allocated_buffers() == 0 && a64.num_allocated_buffers() == 0);
    fm_assert(a4096.num_allocated_buffers() == 0 && a8192.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
void test_merge_of_several_slabs()
{
    using R = slab::memory_resource<tag_merge_of_several_slabs, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr u32 per_slab = 64, n = 8 * per_slab;
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    constexpr u32 freed[] = {6 * per_slab + 5, 2 * per_slab + 9, 7 * per_slab + 63, 5, 2 * per_slab + 40,
                             4 * per_slab};
    constexpr u32 freed_in_sorted_order[] = {5, 2 * per_slab + 9, 2 * per_slab + 40, 4 * per_slab,
                                              6 * per_slab + 5, 7 * per_slab + 63};

    // No slab has a free buffer, so the first allocation merges.
    for (u32 i : freed)
        a.deallocate(p[i]);
    for (u32 i : freed_in_sorted_order)
        p[i] = allocate_bytes(a);
    char* const q = allocate_bytes(a);
    a.deallocate(q);

    for (u32 k = std::size(freed); k-- > 0; )
        a.deallocate(p[freed[k]]);
    fm_assert(a.num_allocated_buffers() == n - std::size(freed));
    for (u32 i : freed_in_sorted_order)
        p[i] = allocate_bytes(a);
    a.deallocate(allocate_bytes(a));
    check_buffers(p, 1024);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
void test_deallocation_far_below_lowest_nonfull_slab()
{
    using R = slab::memory_resource<tag_far_below_lowest_nonfull_slab, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr u32 per_slab = 64, n = 301 * per_slab - 1, far_below = 3 * per_slab + 17;
    Array<char*> p{NoInit, n};
    for (char*& x : p)
        x = allocate_bytes(a);
    a.deallocate(p[far_below]);
    p[far_below] = allocate_bytes(a);
    char* const extra = allocate_bytes(a);
    check_buffers(p, 1024);
    write_pattern(extra, 1024, 193);
    a.deallocate(p[per_slab + 9]);
    p[per_slab + 9] = allocate_bytes(a);
    check_buffers(p, 1024);
    fm_assert(has_pattern(extra, 1024, 193) && a.num_allocated_buffers() == n + 1);
    a.deallocate(extra);
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
void test_slabs_of_one_word_and_of_4096_buffers()
{
    using R = slab::memory_resource<tag_one_word_and_4096_buffers, without_guard_pages(Model)>;
    static_assert(R::template pool_constants<6000, 1>.num_bitmap_words_per_slab == 1);
    static_assert(R::template pool_constants<16, 1>.num_buffers_per_slab == 4096);
    R r;
    const slab::allocator<test_object<6000>, R> a{&r};
    const slab::allocator<test_object<16>, R> b{&r};
    constexpr u32 num_a = 25, b_per_slab = 4096, num_b = 2 * b_per_slab + 3;
    char* p[num_a];
    Array<char*> q{NoInit, num_b};
    for (u32 i = 0; i < num_a; i++)
    {
        p[i] = allocate_bytes(a);
    }
    for (u32 i = 0; i < num_b; i++)
    {
        q[i] = allocate_bytes(b);
    }

    for (u32 i : {24u, 0u, 13u, 9u})
        a.deallocate(p[i]);
    for (u32 i : {8194u, 4095u, 0u, 63u, 4096u, 64u, 2000u})
        b.deallocate(q[i]);
    fm_assert(a.num_allocated_buffers() == num_a - 4 && b.num_allocated_buffers() == num_b - 7);
    for (u32 i : {0u, 9u, 13u, 24u})
        p[i] = allocate_bytes(a);
    for (u32 i : {0u, 63u, 64u, 2000u, 4095u, 4096u, 8194u})
        q[i] = allocate_bytes(b);
    char* const x = allocate_bytes(a);
    char* const y = allocate_bytes(b);
    a.deallocate(x);
    b.deallocate(y);
    for (char* z : p)
        a.deallocate(z);
    for (char* z : q)
        b.deallocate(z);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

constexpr slab::tunables with_arrays_mapped_above_largest_slab = [] {
    slab::tunables tunables = without_guard_pages(single_threaded);
    tunables.max_array_extent_bytes = tunables.max_slab_bytes;
    return tunables;
}();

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
    char* const past = arena.base + (1 << 20);
    if constexpr (Tunables.bytes_until_superpages == slab::tunables::no_superpages)
        fm_assert(!has_superpages && arena.num_committed_superpages == 0);
    else
        fm_assert(arena.num_committed_superpages == (has_superpages ? 1u : 0u));
#ifdef _WIN32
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
    bool has_nh_flag = false;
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
            ret.has_nh_flag = std::strstr(line, " nh") != nullptr;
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
        fm_assert(!read_smaps_fields(arena.base + arena.bytes_until_superpages).has_nh_flag);
    for (u32 i = 0; i < n; i++)
        fm_assert(has_pattern(p[i], bytes, i));
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0);
}
#endif

template<u32 Bytes, typename R>
void touch_buffers_of_new_slabs(R& r, u32 num_bytes, u32 thread)
{
    const slab::allocator<test_object<Bytes>, R> a{&r};
    const u32 n = num_bytes / Bytes;
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        p[i][0] = (char)(i + thread);
        p[i][Bytes - 1] = (char)(i * 3 + thread);
    }
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(p[i][0] == (char)(i + thread) && p[i][Bytes - 1] == (char)(i * 3 + thread));
        a.deallocate(p[i]);
    }
}

void test_threads_creating_slabs_past_bytes_until_superpages()
{
    using R = slab::memory_resource<tag_threads_creating_slabs_past_bytes_until_superpages,
                                   without_guard_pages(multi_threaded)>;
    constexpr u32 num_threads = 4, superpage_bytes = 2 << 20, bytes_per_thread = 8 << 20;
    for (u32 round = 0; round < 4; round++)
    {
        R r;
        run_threads<num_threads>([&](u32 t) {
            if (t == 0)
                touch_buffers_of_new_slabs<4096>(r, bytes_per_thread, t);
            else if (t == 1)
                touch_buffers_of_new_slabs<4112>(r, bytes_per_thread, t);
            else if (t == 2)
                touch_buffers_of_new_slabs<4128>(r, bytes_per_thread, t);
            else
                touch_buffers_of_new_slabs<4144>(r, bytes_per_thread, t);
        });
        const slab::detail::arena& arena = r.arena();
        const u64 end = (u64)arena.bump_offset * 16;
        fm_assert(arena.num_committed_superpages == arena.num_superpage_commits_started);
        if (arena.bytes_until_superpages == slab::tunables::no_superpages)
            fm_assert(arena.num_committed_superpages == 0);
        else
            fm_assert(arena.num_committed_superpages ==
                      (end - arena.bytes_until_superpages + superpage_bytes - 1) / superpage_bytes);
    }
}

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

template<slab::tunables Tunables>
void test_allocator_and_resource_share_pools()
{
    using R = slab::memory_resource<tag_allocator_and_resource, Tunables>;
    R r;
    const slab::allocator<test_object<64>, R> a{&r};
    void* const p = a.allocate();
    void* const q = r.template allocate<64, 1>();
    void* const x = r.template allocate<64, 16>();
    fm_assert(a.num_allocated_buffers() == 3);
    fm_assert((r.template num_allocated_buffers<64, 16>() == 3));
    a.deallocate(q);
    r.template deallocate<64, 1>(x);
    r.template deallocate<64, 16>(p);
    fm_assert(a.num_allocated_buffers() == 0);

    R r2;
    void* const y = r2.template allocate<64, 16>();
    const slab::allocator<test_object<64>, R> b{&r2};
    void* const z = b.allocate();
    fm_assert(b.num_allocated_buffers() == 2);
    b.deallocate(y);
    r2.template deallocate<64, 16>(z);
    fm_assert(b.num_allocated_buffers() == 0);
}

// Sums 64 pools because a container's node size differs between standard libraries.
template<typename R>
u32 num_allocated_16_byte_aligned_buffers(R& r)
{
    return [&]<usize... I>(std::index_sequence<I...>) {
        return (0u + ... + r.template num_allocated_buffers<(I + 1) * 16, 16>());
    }(std::make_index_sequence<64>{});
}

struct alignas(16) key_value
{
    u64 key, value;
};

struct alignas(64) aligned_element { u64 values[8]; };

template<slab::tunables Tunables>
void test_std_allocator()
{
    using R = slab::memory_resource<tag_std_allocator, Tunables>;
    using A = slab::std_allocator<key_value, R>;
    using B = slab::std_allocator<u32, R>;
    using traits = std::allocator_traits<A>;
    static_assert(std::is_same_v<typename traits::template rebind_alloc<u32>, B>);
    static_assert(!traits::is_always_equal::value && !std::is_default_constructible_v<A>);
    static_assert(!traits::propagate_on_container_copy_assignment::value);
    static_assert(!traits::propagate_on_container_move_assignment::value);
    static_assert(!traits::propagate_on_container_swap::value);
    R r, other;
    A a{&r};
    const B b{a};
    const A c{&other};
    fm_assert(a == b && b == a && a != c && b.resource() == &r);
    fm_assert(traits::select_on_container_copy_construction(a).resource() == &r);

    const slab::allocator<key_value, R> s{&r};
    const slab::allocator<aligned_element, R> t{&r};
    constexpr bool has_slabs = R::tunables.buffer_source == slab::buffer_source::slabs;
    if constexpr (has_slabs)
        fm_assert(s.num_committed_slabs() == 0 && t.num_committed_slabs() == 0);
    key_value* const p = construct_at(a.allocate(1), key_value{83, 89});
    fm_assert(s.num_allocated_buffers() == 1 && t.num_allocated_buffers() == 0);
    slab::std_allocator<aligned_element, R> e{a};
    aligned_element* const q = e.allocate(1);
    fm_assert(t.num_allocated_buffers() == 1 && (uptr)q % 64 == 0);
    if constexpr (has_slabs)
        fm_assert(s.num_committed_slabs() == 1 && t.num_committed_slabs() == 1);
    e.deallocate(q, 1);

    key_value* const x = a.allocate(5);
    fm_assert((uptr)x % alignof(key_value) == 0 && s.num_allocated_buffers() == 1);
    for (u32 i = 0; i < 5; i++)
        construct_at(x + i, key_value{i * 97, i * 101});
    for (u32 i = 0; i < 5; i++)
        fm_assert(x[i].key == i * 97 && x[i].value == i * 101);
    a.deallocate(x, 5);
    fm_assert(p->key == 83 && p->value == 89);
    a.deallocate(p, 1);
    fm_assert(s.num_allocated_buffers() == 0 && t.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
void test_std_containers()
{
    using R = slab::memory_resource<tag_std_containers, Tunables>;
    using allocator = slab::std_allocator<key_value, R>;
    constexpr u32 n = 1000;
    R r;
    {
        std::list<key_value, allocator> list{allocator{&r}};
        for (u32 i = 0; i < n; i++)
            list.push_back({i * 7919, i});
        fm_assert(Tunables.has_pool_per_type || num_allocated_16_byte_aligned_buffers(r) >= n);
        list.remove_if([](const key_value& x) { return x.value % 3 == 0; });
        u32 num_left = 0;
        u64 previous = 0;
        for (const key_value& x : list)
        {
            fm_assert(x.value % 3 != 0 && x.key == x.value * 7919 && x.value > previous);
            previous = x.value;
            num_left++;
        }
        fm_assert(num_left == n - (n + 2) / 3);
    }
    fm_assert(num_allocated_16_byte_aligned_buffers(r) == 0);
    {
        using map_allocator = slab::std_allocator<std::pair<const u64, u64>, R>;
        std::unordered_map<u64, u64, std::hash<u64>, std::equal_to<u64>, map_allocator> map{map_allocator{&r}};
        for (u32 i = 0; i < n; i++)
            map.emplace((u64)i * 7919 % 100003, i);
        fm_assert(map.size() == n && (Tunables.has_pool_per_type || num_allocated_16_byte_aligned_buffers(r) >= n));
        std::erase_if(map, [](const auto& x) { return x.second % 2 == 0; });
        fm_assert(map.size() == n / 2);
        for (u32 i = 0; i < n; i++)
        {
            const auto it = map.find((u64)i * 7919 % 100003);
            fm_assert(i % 2 == 0 ? it == map.end() : it != map.end() && it->second == i);
        }
    }
    fm_assert(num_allocated_16_byte_aligned_buffers(r) == 0);
    {
        const slab::allocator<aligned_element, R> v{&r};
        std::vector<aligned_element, slab::std_allocator<aligned_element, R>> vector{
            slab::std_allocator<aligned_element, R>{&r}};
        vector.reserve(1);
        fm_assert(v.num_allocated_buffers() == 1);
        for (u64 i = 0; i < 100; i++)
            vector.push_back({{i * 31, i * 37}});
        fm_assert((uptr)vector.data() % 64 == 0 && v.num_allocated_buffers() == 0);
        for (usize i = 0; i < 100; i++)
            fm_assert(vector[i].values[0] == i * 31 && vector[i].values[1] == i * 37);
    }
    fm_assert(num_allocated_16_byte_aligned_buffers(r) == 0);
}

void test_destroying_after_lock_free_deallocation()
{
    using R = slab::memory_resource<tag_destroying_after_lock_free_deallocation,
                                   without_guard_pages(single_allocating_thread)>;
    R r;
    void* p[3];
    for (u32 i = 0; i < 3; i++)
        p[i] = r.allocate<64, 8>();
    for (u32 i = 0; i < 3; i++)
        r.deallocate<64, 8>(p[i]);
}

void test_alignment_above_4096()
{
    using R = slab::memory_resource<tag_aligned_8_kib, without_guard_pages(single_threaded)>;
    static_assert(has_num_committed_slabs<R, 8192, 8192>);
    static_assert(can_count_committed_slabs<slab::allocator<aligned_8_kib_object, R>>);
    R r;
    const slab::allocator<aligned_8_kib_object, R> a{&r};
    char* p[3];
    for (u32 i = 0; i < 3; i++)
    {
        p[i] = allocate_bytes(a);
        fm_assert((uptr)p[i] % 8192 == 0);
        p[i][8191] = (char)(i + 83);
    }
    for (u32 i = 0; i < 3; i++)
    {
        fm_assert(p[i][8191] == (char)(i + 83));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

template<slab::tunables Tunables>
void test_64_byte_alignment()
{
    using R = slab::memory_resource<tag_64_byte_alignment, Tunables>;
    using A = slab::std_allocator<aligned_element, R>;
    constexpr usize num_elements_above_largest_slab = Tunables.max_slab_bytes / sizeof(aligned_element) + 1;
    R r;
    // Its slab ends 48 bytes past a multiple of 64, so the next extent begins with padding.
    const slab::allocator<test_object<48>, R> b{&r};
    char* const x = allocate_bytes(b);
    const slab::allocator<aligned_element, R> s{&r};
    A a{&r};
    char* const p[] = {
        reinterpret_cast<char*>(a.allocate(100)),
        allocate_bytes(s),
        allocate_bytes(s),
        reinterpret_cast<char*>(a.allocate(1)),
        reinterpret_cast<char*>(a.allocate(8)),
        reinterpret_cast<char*>(a.allocate(num_elements_above_largest_slab)),
        static_cast<char*>(r.template allocate<64, 64>()),
        static_cast<char*>(r.template allocate<200, 64>()),
        static_cast<char*>(r.template allocate<70000, 64>()),
    };
    for (u32 i = 0; i < std::size(p); i++)
    {
        fm_assert((uptr)p[i] % 64 == 0);
        p[i][0] = (char)(i * 7 + 11);
        p[i][63] = (char)(i * 13 + 17);
    }
    for (u32 i = 0; i < std::size(p); i++)
        fm_assert(p[i][0] == (char)(i * 7 + 11) && p[i][63] == (char)(i * 13 + 17));
    fm_assert(s.num_allocated_buffers() == (Tunables.has_pool_per_type ? 3u : 4u));
    a.deallocate(reinterpret_cast<aligned_element*>(p[0]), 100);
    s.deallocate(p[1]);
    s.deallocate(p[2]);
    a.deallocate(reinterpret_cast<aligned_element*>(p[3]), 1);
    a.deallocate(reinterpret_cast<aligned_element*>(p[4]), 8);
    a.deallocate(reinterpret_cast<aligned_element*>(p[5]), num_elements_above_largest_slab);
    r.template deallocate<64, 64>(p[6]);
    r.template deallocate<200, 64>(p[7]);
    r.template deallocate<70000, 64>(p[8]);
    b.deallocate(x);
    fm_assert(s.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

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

void test_operator_new_in_slab_allocator()
{
    constexpr slab::tunables tunables{.buffer_source = slab::buffer_source::operator_new, .has_pool_per_type = false};
    using R = slab::memory_resource<tag_operator_new, tunables>;
    static_assert(!has_num_committed_slabs<R, 48, 16>);
    static_assert(!can_count_committed_slabs<slab::allocator<test_object<40>, R>>);
    R r;
    const slab::allocator<test_object<40>, R> a{&r};
    char* const p = allocate_bytes(a);
    char* const q = allocate_bytes(a);
    char* const s = static_cast<char*>(r.allocate<40, 8>());
    fm_assert((uptr)p % 16 == 0 && (uptr)q % 16 == 0 && (uptr)s % 16 == 0 && a.num_allocated_buffers() == 3);
#if fm_ASAN
    fm_assert(is_owned_by_asan_allocator(p) && is_owned_by_asan_allocator(s));
    fm_assert(!is_poisoned(p + 39) && is_poisoned(p + 40));
#endif
    r.deallocate<40, 8>(s);
    a.deallocate(p);
#if fm_ASAN
    fm_assert(!is_owned_by_asan_allocator(p) && is_poisoned(p));
#endif
    fm_assert(a.num_allocated_buffers() == 1);
    a.deallocate(q);

    char* const x = static_cast<char*>(r.allocate<8192, 8192>());
    char* const y = static_cast<char*>(r.allocate<69632, 4096>());
    char* const w = static_cast<char*>(r.allocate<65537, 1>());
    fm_assert((uptr)x % 8192 == 0 && (uptr)y % 4096 == 0 && (uptr)w % 16 == 0);
    fm_assert(r.num_allocated_buffers<8192, 8192>() == 1);
#if fm_ASAN
    fm_assert(is_owned_by_asan_allocator(x) && is_owned_by_asan_allocator(y) && is_owned_by_asan_allocator(w));
    fm_assert(!is_poisoned(w + 65536) && is_poisoned(w + 65537));
#endif
    r.deallocate<8192, 8192>(x);
    r.deallocate<69632, 4096>(y);
    r.deallocate<65537, 1>(w);

    slab::std_allocator<u64, R> c{&r};
    u64* const v = c.allocate(16);
    fm_assert((r.num_allocated_buffers<128, 16>() == 1));
    c.deallocate(v, 16);
    constexpr usize num_elements[] = {16, 450, 8750};
    for (usize n : num_elements)
    {
        char* const u = reinterpret_cast<char*>(c.allocate(n));
        fm_assert((uptr)u % 16 == 0);
#if fm_ASAN
        fm_assert(is_owned_by_asan_allocator(u));
        fm_assert(!is_poisoned(u + n * sizeof(u64) - 1) && is_poisoned(u + n * sizeof(u64)));
#endif
        c.deallocate(reinterpret_cast<u64*>(u), n);
    }
    fm_assert(a.num_allocated_buffers() == 0 && r.num_allocated_buffers<128, 16>() == 0);
    fm_assert(r.num_allocated_buffers<8192, 8192>() == 0 && !r.arena().base);
}

template<slab::thread_model Model, usize Align>
void test_operator_new_large_buffers()
{
    constexpr slab::tunables tunables{.max_slab_bytes = 8192, .max_array_extent_bytes = 65536,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::operator_new};
    using R = slab::memory_resource<tag_operator_new_large_buffers, tunables>;
    R r;
    char* const small = static_cast<char*>(r.template allocate<37, 1>());
    fm_assert((r.template num_allocated_buffers<37, 1>() == 1));
    fm_assert(r.num_allocated_large_buffers() == 0);
    char* const object = static_cast<char*>(r.template allocate<9001, Align>());
    fm_assert(r.num_allocated_large_buffers() == 1);
    char* const array = static_cast<char*>(r.template allocate_array<Align>(9007));
    fm_assert(r.num_allocated_large_buffers() == 2);
    char* const large = static_cast<char*>(r.template allocate_array<Align>(65553));
    fm_assert(r.num_allocated_large_buffers() == 3);
    constexpr usize alignment = Align < 16 ? 16 : Align;
    fm_assert((uptr)object % alignment == 0 && (uptr)array % alignment == 0 && (uptr)large % alignment == 0);
    write_pattern(small, 37, 193);
    write_pattern(object, 9001, 197);
    write_pattern(array, 9007, 199);
    write_pattern(large, 65553, 211);
    r.release_unused_memory();
    fm_assert(r.num_allocated_large_buffers() == 3 && !r.arena().base);
    fm_assert(has_pattern(small, 37, 193) && has_pattern(object, 9001, 197));
    fm_assert(has_pattern(array, 9007, 199) && has_pattern(large, 65553, 211));
    auto deallocate = [&](u32 i) {
        if (i == 0)
            r.template deallocate<9001, Align>(object);
        else if (i == 1)
            r.template deallocate_array<Align>(array, 9007);
        else
            r.template deallocate_array<Align>(large, 65553);
    };
    if constexpr (Model == single_threaded)
        for (u32 i = 0; i < 3; i++)
        {
            deallocate(i);
            fm_assert(r.num_allocated_large_buffers() == 2 - i);
        }
    else
        run_threads<3>(deallocate);
    fm_assert(r.num_allocated_large_buffers() == 0);
    fm_assert((r.template num_allocated_buffers<37, 1>() == 1));
    r.template deallocate<37, 1>(small);
    fm_assert((r.template num_allocated_buffers<37, 1>() == 0));
}

constexpr slab::tunables with_8_kib_slabs{.arena_reservation_bytes = usize{1} << 30, .max_slab_bytes = 8192,
                                         .buffer_source = slab::buffer_source::slabs,
                                         .is_empty_slab_given_back = true};

void test_slab_given_back_to_pool_of_other_size()
{
    using R = slab::memory_resource<tag_slab_given_back_to_pool_of_other_size, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<stamped_buffer, R> b{&r};
    constexpr u32 per_a_slab = 64, per_b_slab = 1024, n = 4 * per_a_slab;
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 1024, i);
    }
    for (u32 i = 0; i < 3 * per_a_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_committed_slabs() == 2);
    const u32 bump_offset = r.arena().bump_offset;

    Array<stamped_buffer*> q{NoInit, 2 * per_b_slab};
    for (u32 i = 0; i < 2 * per_b_slab; i++)
    {
        q[i] = b.construct();
        write_stamp(*q[i], i);
    }
    fm_assert(r.arena().bump_offset == bump_offset && b.num_committed_slabs() == 2);
    for (u32 i = 0; i < per_a_slab; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 1024, i);
    }
    for (u32 i = 0; i < 2 * per_b_slab; i++)
    {
        fm_assert(read_stamp(*q[i]) == i);
        b.destroy(q[i]);
    }
    for (u32 i = 0; i < n; i++)
        if (i < per_a_slab || i >= 3 * per_a_slab)
        {
            fm_assert(has_pattern(p[i], 1024, i));
            a.deallocate(p[i]);
        }
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_freed_extent_merging_with_both_neighbours()
{
    using R = slab::memory_resource<tag_freed_extent_merging_with_both_neighbours,
                                   without_guard_pages(single_threaded)>;
    static_assert(R::pool_constants<40960, 1>.slab_bytes == 40960);
    static_assert(R::pool_constants<57344, 1>.slab_bytes == 57344);
    R r;
    const slab::allocator<test_object<40960>, R> a{&r};
    const slab::allocator<test_object<65536>, R> b{&r};
    const slab::allocator<test_object<57344>, R> c{&r};
    char* p[5];
    for (u32 i = 0; i < 5; i++)
        p[i] = allocate_bytes(a);
    a.deallocate(p[0]);
    a.deallocate(p[1]);
    a.deallocate(p[3]);
    a.deallocate(p[2]);
    fm_assert(a.num_committed_slabs() == 2);
    const u32 bump_offset = r.arena().bump_offset;

    char* const q = allocate_bytes(b);
    char* const s = allocate_bytes(c);
    fm_assert(r.arena().bump_offset == bump_offset);
    q[0] = 101;
    q[65535] = 103;
    s[0] = 107;
    s[57343] = 109;
    fm_assert(q[0] == 101 && q[65535] == 103 && s[0] == 107 && s[57343] == 109);
    b.deallocate(q);
    c.deallocate(s);
    a.deallocate(p[4]);
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

constexpr slab::tunables single_threaded_without_guard_pages(bool is_slab_of_last_deallocation_cached)
{
    slab::tunables t = without_guard_pages(single_threaded);
    t.is_slab_of_last_deallocation_cached = is_slab_of_last_deallocation_cached;
    return t;
}

template<bool IsSlabOfLastDeallocationCached>
void test_slab_index_reused_with_other_extent()
{
    using R = slab::memory_resource<tag_slab_index_reused_with_other_extent,
                                   single_threaded_without_guard_pages(IsSlabOfLastDeallocationCached)>;
    R r;
    const slab::allocator<test_object<40960>, R> a{&r};
    char* p[6];
    for (u32 i = 0; i < 6; i++)
        p[i] = allocate_bytes(a);
    a.deallocate(p[1]);
    a.deallocate(p[2]);
    a.deallocate(p[4]);
    fm_assert(a.num_committed_slabs() == 4);

    char* const q1 = allocate_bytes(a);
    char* const q2 = allocate_bytes(a);
    char* const q3 = allocate_bytes(a);
    a.deallocate(q2);
    char* const q4 = allocate_bytes(a);
    char* const live[] = {q1, q3, q4, p[0], p[3], p[5]};
    check_buffers(live, 40960);
    for (char* q : {q1, q3, q4, p[0], p[3], p[5]})
        a.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0);
}

void test_rest_below_4_kib_staying_inside_slab()
{
    using R = slab::memory_resource<tag_rest_below_4_kib_staying_inside_slab, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<65536>, R> a{&r};
    const slab::allocator<test_object<48>, R> b{&r};
    constexpr u32 per_b_slab = 1365;
    char* p[3];
    for (u32 i = 0; i < 3; i++)
        p[i] = allocate_bytes(a);
    a.deallocate(p[0]);
    a.deallocate(p[1]);

    Array<char*> q{NoInit, 2 * per_b_slab};
    for (u32 i = 0; i < 2 * per_b_slab; i++)
        q[i] = allocate_bytes(b);
    check_buffers(q, 48);
    // The arena took back the empty slab `a` kept.
    for (u32 i = 2 * per_b_slab; i-- > 0; )
        b.deallocate(q[i]);
    fm_assert(b.num_committed_slabs() == 1);
    const u32 bump_offset = r.arena().bump_offset;

    p[0] = allocate_bytes(a);
    p[1] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_pools_taking_back_their_given_back_slabs()
{
    using R = slab::memory_resource<tag_pools_taking_back_their_given_back_slabs, without_guard_pages(single_threaded)>;
    constexpr u32 per_a_slab = 1365, per_b_slab = 1024;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    Array<char*> p{NoInit, 2 * per_a_slab}, q{NoInit, 2 * per_b_slab};
    for (u32 k = 0; k < 2; k++)
    {
        for (u32 i = k * per_a_slab; i < (k + 1) * per_a_slab; i++)
            p[i] = allocate_bytes(a);
        for (u32 i = k * per_b_slab; i < (k + 1) * per_b_slab; i++)
            q[i] = allocate_bytes(b);
    }
    // A 48-byte slab spans 65520 bytes, so the 64-byte slab after it starts 16 bytes past its end.
    const u32 bump_offset = r.arena().bump_offset;

    for (char* x : q)
        b.deallocate(x);
    fm_assert(b.num_committed_slabs() == 1);
    for (u32 i = 0; i < 2 * per_b_slab; i++)
        q[i] = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);

    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_committed_slabs() == 1);
    for (u32 i = 0; i < 2 * per_a_slab; i++)
        p[i] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);

    for (char* x : p)
        a.deallocate(x);
    for (char* x : q)
        b.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_64_byte_pool_slab_after_48_byte_pool_slab()
{
    using R = slab::memory_resource<tag_64_byte_pool_slab_after_48_byte_pool_slab,
                                   without_guard_pages(single_threaded)>;
    constexpr u32 per_b_slab = 1024;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    char* const x = allocate_bytes(a);
    write_pattern(x, 48, per_b_slab);
    Array<char*> q{NoInit, per_b_slab};
    for (u32 i = 0; i < per_b_slab; i++)
    {
        q[i] = allocate_bytes(b);
        write_pattern(q[i], 64, i);
    }
    check_buffers(q, 64);
    for (u32 i = 0; i < per_b_slab; i++)
        fm_assert(has_pattern(q[i], 64, i));
    fm_assert(has_pattern(x, 48, per_b_slab));
    for (char* y : q)
        b.deallocate(y);
    a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_4096_aligned_pool_taking_padding_from_free_extent()
{
    using R = slab::memory_resource<tag_4096_aligned_pool_taking_padding_from_free_extent, with_8_kib_slabs>;
    static_assert(R::pool_constants<4112, 1>.slab_bytes == 4112);
    static_assert(R::pool_constants<4096, 4096>.slab_bytes == 8192);
    R r;
    const slab::allocator<test_object<4112>, R> a{&r};
    const slab::allocator<object_aligned_4096, R> b{&r};
    char* p[6];
    for (u32 i = 0; i < 6; i++)
        p[i] = allocate_bytes(a);
    a.deallocate(p[4]);
    for (u32 i = 1; i <= 3; i++)
        a.deallocate(p[i]);
    const u32 bump_offset = r.arena().bump_offset;

    char* q[4];
    q[0] = allocate_bytes(b);
    q[1] = allocate_bytes(b);
    fm_assert((uptr)q[0] % 4096 == 0 && (uptr)q[1] % 4096 == 0);
    fm_assert(r.arena().bump_offset == bump_offset);
    q[2] = allocate_bytes(b);
    q[3] = allocate_bytes(b);
    for (u32 i = 4; i-- > 0; )
        b.deallocate(q[i]);

    // The arena took back the empty slab `a` kept when `b` needed bytes for its second slab.
    p[4] = allocate_bytes(a);
    p[1] = allocate_bytes(a);
    p[2] = allocate_bytes(a);
    for (u32 i : {0u, 1u, 2u, 4u, 5u})
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_8192_aligned_pool_leaving_front_of_free_extent()
{
    using R = slab::memory_resource<tag_8192_aligned_pool_leaving_front_of_free_extent, with_8_kib_slabs>;
    static_assert(R::pool_constants<8192, 8192>.slab_bytes == 8192);
    R r;
    const slab::allocator<test_object<4112>, R> a{&r};
    const slab::allocator<aligned_8_kib_object, R> b{&r};
    char* p[8];
    for (u32 i = 0; i < 8; i++)
        p[i] = allocate_bytes(a);
    a.deallocate(p[6]);
    for (u32 i = 2; i <= 5; i++)
        a.deallocate(p[i]);
    const u32 bump_offset = r.arena().bump_offset;

    char* const q = allocate_bytes(b);
    p[6] = allocate_bytes(a);
    p[2] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);

    char* const s = allocate_bytes(b);
    p[3] = allocate_bytes(a);
    b.deallocate(q);
    b.deallocate(s);
    for (u32 i : {0u, 1u, 2u, 3u, 6u, 7u})
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

void test_free_extents_staying_in_their_resource()
{
    using R = slab::memory_resource<tag_free_extents_staying_in_their_resource, without_guard_pages(single_threaded)>;
    R r1, r2;
    const slab::allocator<test_object<65536>, R> a1{&r1}, a2{&r2};
    const slab::allocator<test_object<48>, R> b1{&r1}, b2{&r2};
    char* p[3];
    for (char*& x : p)
        x = allocate_bytes(a1);
    char* const x0 = allocate_bytes(a2);
    char* const x1 = allocate_bytes(a2);
    a1.deallocate(p[0]);
    a1.deallocate(p[1]);

    char* const q2 = allocate_bytes(b2);
    char* const q1 = allocate_bytes(b1);
    b1.deallocate(q1);
    b2.deallocate(q2);
    a1.deallocate(p[2]);
    a2.deallocate(x0);
    a2.deallocate(x1);
    fm_assert(a1.num_allocated_buffers() == 0 && a2.num_allocated_buffers() == 0);
}

constexpr u32 array_size_classes[] = {
    16, 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 640, 768, 896, 1024,
    1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192,
    10240, 12288, 14336, 16384, 20480, 24576, 28672, 32768,
};

constexpr bool has_jemalloc_size_classes()
{
    u32 bytes = 0;
    for (u32 size_class : array_size_classes)
        for (; bytes <= size_class; bytes++)
            if (slab::detail::array_size_class_bytes(bytes, 1) != size_class)
                return false;
    return slab::detail::max_array_size_class_bytes == 32768;
}

template<typename R, usize Align>
constexpr bool has_array_size_class_indexes()
{
    for (u32 last = 0; last <= slab::detail::max_array_size_class_bytes; last += 16)
        for (u32 bytes : {last ? last - 15 : 0, last})
            if (R::template array_size_class_index<Align>(bytes) !=
                R::size_class_index(slab::detail::array_size_class_bytes(bytes, Align), Align))
                return false;
    return true;
}

static_assert(has_array_size_class_indexes<default_resource, 1>());
static_assert(has_array_size_class_indexes<default_resource, 16>());
static_assert(has_array_size_class_indexes<slab::memory_resource<tag_size_classes, with_8_kib_slabs>, 1>());
static_assert(has_array_size_class_indexes<slab::memory_resource<tag_size_classes, with_8_kib_slabs>, 16>());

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

void test_arrays_at_size_class_boundaries()
{
    using R = slab::memory_resource<tag_arrays_at_size_class_boundaries, without_guard_pages(single_threaded)>;
    static_assert(has_jemalloc_size_classes());
    static_assert(slab::detail::array_size_class_bytes(100, 64) == 128);
    static_assert(slab::detail::array_size_class_bytes(129, 4096) == 4096);
    R r;
    slab::std_allocator<char, R> a{&r};
    constexpr u32 sizes[] = {128, 129, 3584, 3585, 4096, 4097, 8192, 8193, 16385, 32768, 32769};
    char* p[std::size(sizes)];
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        p[i] = a.allocate(sizes[i]);
        write_pattern(p[i], sizes[i], i);
    }
    fm_assert((r.num_allocated_buffers<128, 16>() == 1 && r.num_allocated_buffers<160, 16>() == 1 &&
               r.num_allocated_buffers<3584, 16>() == 1 && r.num_allocated_buffers<4096, 16>() == 2 &&
               r.num_allocated_buffers<5120, 16>() == 1 && r.num_allocated_buffers<8192, 16>() == 1 &&
               r.num_allocated_buffers<10240, 16>() == 1 && r.num_allocated_buffers<20480, 16>() == 1 &&
               r.num_allocated_buffers<32768, 16>() == 1));
    fm_assert(r.arena().num_allocated_array_extents == 1);
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        fm_assert(has_pattern(p[i], sizes[i], i));
        a.deallocate(p[i], sizes[i]);
        p[i] = a.allocate(sizes[i]);
        write_pattern(p[i], sizes[i], i + 193);
    }
    for (u32 i = std::size(sizes); i-- > 0; )
    {
        fm_assert(has_pattern(p[i], sizes[i], i + 193));
        a.deallocate(p[i], sizes[i]);
    }
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

template<slab::thread_model Model>
void test_arrays_of_each_size_class_through_std_allocator()
{
    using R = slab::memory_resource<tag_arrays_of_each_size_class_through_std_allocator, without_guard_pages(Model)>;
    constexpr u32 num_classes = std::size(array_size_classes), n = 6;
    // Odd i takes the smallest size of class c.
    // For c = 0 that is 2, since std_allocator allocates a single char as an object.
    auto array_bytes = [](u32 c, u32 i) -> u32 {
        return i % 2 == 0 ? array_size_classes[c] : c == 0 ? 2 : array_size_classes[c - 1] + 1;
    };
    auto has_num_allocated_buffers_in_each_class = [](R& r, u32 num) {
        return [&]<usize... I>(std::index_sequence<I...>) {
            return ((r.template num_allocated_buffers<array_size_classes[I], 16>() == num) && ...);
        }(std::make_index_sequence<num_classes>{});
    };
    R r;
    slab::std_allocator<char, R> a{&r};
    char* p[num_classes][n];
    for (u32 c = 0; c < num_classes; c++)
        for (u32 i = 0; i < n; i++)
        {
            p[c][i] = a.allocate(array_bytes(c, i));
            write_pattern(p[c][i], array_bytes(c, i), c * n + i);
        }
    for (u32 c = 0; c < num_classes; c++)
        check_buffers(p[c], array_bytes(c, 1));
    fm_assert(has_num_allocated_buffers_in_each_class(r, n));
    for (u32 c = num_classes; c-- > 0; )
        for (u32 i = 0; i < n; i += 2)
        {
            fm_assert(has_pattern(p[c][i], array_bytes(c, i), c * n + i));
            a.deallocate(p[c][i], array_bytes(c, i));
        }
    fm_assert(has_num_allocated_buffers_in_each_class(r, n / 2));
    for (u32 c = 0; c < num_classes; c++)
        for (u32 i = 1; i < n; i += 2)
        {
            fm_assert(has_pattern(p[c][i], array_bytes(c, i), c * n + i));
            a.deallocate(p[c][i], array_bytes(c, i));
        }
    fm_assert(has_num_allocated_buffers_in_each_class(r, 0));
}

template<slab::tunables Tunables>
void test_arrays_of_two_sizes_sharing_pool()
{
    using R = slab::memory_resource<tag_arrays_of_two_sizes_sharing_pool, Tunables>;
    R r;
    slab::std_allocator<char, R> a{&r};
    slab::std_allocator<u32, R> b{&r};
    char* const p = a.allocate(130);
    char* const q = reinterpret_cast<char*>(b.allocate(40));
    char* const s = static_cast<char*>(r.template allocate<150, 8>());
    fm_assert((r.template num_allocated_buffers<160, 16>() == 3));
    if constexpr (Tunables.buffer_source == slab::buffer_source::slabs)
        fm_assert((r.template num_committed_slabs<160, 16>() == 1));
    write_pattern(p, 130, 1);
    write_pattern(q, 160, 2);
    write_pattern(s, 150, 3);
    fm_assert(has_pattern(p, 130, 1) && has_pattern(q, 160, 2) && has_pattern(s, 150, 3));
    a.deallocate(p, 130);
    fm_assert((r.template num_allocated_buffers<160, 16>() == 2));
    b.deallocate(reinterpret_cast<u32*>(q), 40);
    r.template deallocate<150, 8>(s);
    fm_assert((r.template num_allocated_buffers<160, 16>() == 0));
}

void test_freed_array_extent_merging_and_serving_slab()
{
    using R = slab::memory_resource<tag_freed_array_extent_merging_and_serving_slab,
                                   without_guard_pages(single_threaded)>;
    R r;
    slab::std_allocator<char, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    constexpr u32 array_bytes = 49152;
    char* p[4];
    for (char*& x : p)
        x = a.allocate(array_bytes);
    const slab::detail::arena& arena = r.arena();
    a.deallocate(p[0], array_bytes);
    a.deallocate(p[2], array_bytes);
    a.deallocate(p[1], array_bytes);
    const u32 bump_offset = arena.bump_offset;

    char* const q = allocate_bytes(b);
    char* const s = a.allocate(8192);
    fm_assert(arena.bump_offset == bump_offset);
    write_pattern(q, 64, 1);
    write_pattern(s, 8192, 2);
    fm_assert(has_pattern(q, 64, 1) && has_pattern(s, 8192, 2));
    b.deallocate(q);
    a.deallocate(s, 8192);
    a.deallocate(p[3], array_bytes);
    fm_assert(b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
void test_arena_counting_allocated_array_extents()
{
    using R = slab::memory_resource<tag_arena_counting_allocated_array_extents, without_guard_pages(Model)>;
    R r;
    slab::std_allocator<char, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    const slab::detail::arena& arena = r.arena();
    char* const p = a.allocate(65536);
    char* const x = allocate_bytes(b);
    char* const q = a.allocate(3584);
    constexpr usize mapped_bytes = R::tunables.max_array_extent_bytes + 16;
    char* const s = a.allocate(mapped_bytes);
    char* const s2 = a.allocate(mapped_bytes + 16);
    fm_assert(r.num_allocated_large_buffers() == 2);
    a.deallocate(s2, mapped_bytes + 16);
    fm_assert(r.num_allocated_large_buffers() == 1);
    fm_assert(arena.num_allocated_array_extents == 1);
    a.deallocate(p, 65536);
    fm_assert(arena.num_allocated_array_extents == 0);
    char* const t = a.allocate(65536);
    char* const u = a.allocate(73728);
    fm_assert(arena.num_allocated_array_extents == 2);
    a.deallocate(t, 65536);
    fm_assert(arena.num_allocated_array_extents == 1);
    b.deallocate(x);
    a.deallocate(q, 3584);
    a.deallocate(s, mapped_bytes);
    fm_assert(r.num_allocated_large_buffers() == 0);
    a.deallocate(u, 73728);
}

template<slab::thread_model Model>
void test_array_extent_pending_until_next_extent()
{
    using R = slab::memory_resource<tag_array_extent_pending_until_next_extent, without_guard_pages(Model)>;
    constexpr u32 bytes = 65536;
    R r;
    slab::std_allocator<char, R> a{&r};
    const slab::detail::arena& arena = r.arena();
    char* const p = a.allocate(bytes);
    char* const q = a.allocate(bytes);
    a.deallocate(p, bytes);
    fm_assert(arena.num_allocated_array_extents == 1);
    const u32 bump_offset = arena.bump_offset;
    char* const s = a.allocate(bytes);
    fm_assert(arena.bump_offset == bump_offset && arena.num_allocated_array_extents == 2);
    write_pattern(s, bytes, 1);
    write_pattern(q, bytes, 2);
    fm_assert(has_pattern(s, bytes, 1) && has_pattern(q, bytes, 2));
    a.deallocate(s, bytes);
    a.deallocate(q, bytes);
}

void test_free_extent_of_more_than_4_mib()
{
    using R = slab::memory_resource<tag_free_extent_of_more_than_4_mib, without_guard_pages(single_threaded)>;
    constexpr u32 num_arrays = 80, array_bytes = 65536;
    R r;
    slab::std_allocator<char, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    char* p[num_arrays];
    for (char*& x : p)
        x = a.allocate(array_bytes);
    const slab::detail::arena& arena = r.arena();
    for (char* x : p)
        a.deallocate(x, array_bytes);
    const u32 bump_offset = arena.bump_offset;
    char* const q = a.allocate(8192);
    char* const s = allocate_bytes(b);
    fm_assert(arena.bump_offset == bump_offset);
    write_pattern(q, 8192, 1);
    write_pattern(s, 64, 2);
    fm_assert(has_pattern(q, 8192, 1) && has_pattern(s, 64, 2));
    b.deallocate(s);
    a.deallocate(q, 8192);
    fm_assert(b.num_allocated_buffers() == 0);
}

void test_2_mib_array_at_8192_alignment_from_free_extent()
{
    using R = slab::memory_resource<tag_2_mib_array_at_8192_alignment,
                                   slab::tunables{.max_slab_bytes = 2 << 20,
                                                 .buffer_source = slab::buffer_source::slabs,
                                                 .is_empty_slab_given_back = true}>;
    constexpr u32 array_bytes = 2 << 20;
    R r;
    const slab::detail::arena& arena = r.arena();
    char* const p = static_cast<char*>(r.allocate_array<16>(array_bytes));
    char* const q = static_cast<char*>(r.allocate_array<16>(array_bytes));
    r.deallocate_array<16>(p, array_bytes);
    r.deallocate_array<16>(q, array_bytes);
    const u32 bump_offset = arena.bump_offset;
    char* const s = static_cast<char*>(r.allocate_array<8192>(array_bytes));
    fm_assert(arena.bump_offset == bump_offset);
    write_pattern(s, array_bytes, 1);
    fm_assert(has_pattern(s, array_bytes, 1));
    r.deallocate_array<8192>(s, array_bytes);
}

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

template<slab::thread_model Model>
void test_freed_1_mib_array_extent_reused()
{
    using R = slab::memory_resource<tag_freed_1_mib_array_extent_reused, without_guard_pages(Model)>;
    constexpr u32 bytes = 1 << 20;
    static_assert(bytes > R::tunables.max_slab_bytes);
    R r;
    const slab::detail::arena& arena = r.arena();
    slab::std_allocator<char, R> a{&r};
    char* const p = a.allocate(bytes);
    const u32 bump_offset = arena.bump_offset;
    a.deallocate(p, bytes);
    char* const q = a.allocate(bytes);
    fm_assert(arena.bump_offset == bump_offset && arena.num_allocated_array_extents == 1);
    write_pattern(q, bytes, 1);
    fm_assert(has_pattern(q, bytes, 1));
    a.deallocate(q, bytes);
}

template<slab::thread_model Model>
void test_free_extent_ending_at_bump_offset_extended()
{
    using R = slab::memory_resource<tag_free_extent_ending_at_bump_offset_extended, without_guard_pages(Model)>;
    constexpr u32 bytes = 1 << 20, longer_bytes = 3 << 19;
    R r;
    const slab::detail::arena& arena = r.arena();
    slab::std_allocator<char, R> a{&r};
    char* p[3];
    for (char*& x : p)
        x = a.allocate(bytes);
    a.deallocate(p[2], bytes);
    char* const q = a.allocate(longer_bytes);
    fm_assert((usize)arena.bump_offset * 16 <= 2 * bytes + longer_bytes);
    write_pattern(q, longer_bytes, 1);
    fm_assert(has_pattern(q, longer_bytes, 1));
    a.deallocate(q, longer_bytes);
    a.deallocate(p[0], bytes);
    a.deallocate(p[1], bytes);
}

void test_uncoalesced_array_extents_fitting_behind_list_head()
{
    using R = slab::memory_resource<tag_uncoalesced_array_extents_fitting_behind_list_head,
                                   without_guard_pages(single_threaded)>;
    // All on one uncoalesced list, and over 4096 bytes apart, so each extent fits only its own size.
    constexpr u32 sizes[] = {1005000, 1000000, 1010000};
    R r;
    const slab::detail::arena& arena = r.arena();
    slab::std_allocator<char, R> a{&r};
    char* p[std::size(sizes)];
    for (u32 i = 0; i < std::size(sizes); i++)
        p[i] = a.allocate(sizes[i]);
    for (u32 i = 0; i < std::size(sizes); i++)
        a.deallocate(p[i], sizes[i]);
    const u32 bump_offset = arena.bump_offset;
    char* q[std::size(sizes)];
    q[1] = a.allocate(sizes[1]);
    q[0] = a.allocate(sizes[0]);
    q[2] = a.allocate(sizes[2]);
    fm_assert(arena.bump_offset == bump_offset);
    for (u32 i = 0; i < std::size(sizes); i++)
        write_pattern(q[i], sizes[i], i + 1);
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        fm_assert(has_pattern(q[i], sizes[i], i + 1));
        a.deallocate(q[i], sizes[i]);
    }
}

template<slab::thread_model Model, bool IsEmptySlabGivenBack>
void test_slabs_of_pool_that_stopped_allocating_reused()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                     .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<tag_slabs_of_pool_that_stopped_allocating_reused, tunables>;
    constexpr u32 n = 20 * 1024;
    R r;
    const slab::allocator<test_object<64>, R> a{&r};
    const slab::allocator<test_object<128>, R> b{&r};
    Array<char*> p{NoInit, n};
    for (char*& x : p)
        x = allocate_bytes(a);
    const u32 bump_offset = r.arena().bump_offset;
    for (char* x : p)
        a.deallocate(x);
    for (u32 i = 0; i < n / 2; i++)
        p[i] = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);
    for (u32 i = 0; i < n / 2; i++)
        b.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model, bool IsEmptySlabGivenBack>
void test_one_array_per_size_class_reusing_one_slab()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                     .is_empty_slab_given_back = IsEmptySlabGivenBack};
    using R = slab::memory_resource<tag_one_array_per_size_class_reusing_one_slab, tunables>;
    R r;
    u32 last_index = (u32)-1, num_size_classes = 0;
    for (u32 bytes = 16; bytes <= slab::detail::max_array_size_class_bytes; bytes += 16)
        if (const u32 index = R::template array_size_class_index<16>(bytes); index != last_index)
        {
            last_index = index;
            num_size_classes++;
            void* const p = r.template allocate_array<16>(bytes);
            r.template deallocate_array<16>(p, bytes);
        }
    fm_assert(num_size_classes > 16 && (usize)r.arena().bump_offset * 16 <= 2 * tunables.max_slab_bytes);
}

template<slab::thread_model Model>
void test_emptied_slabs_reused_by_arrays()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_emptied_slabs_reused_by_arrays, tunables>;
    constexpr u32 per_slab = 64, num_slabs = 24, n = num_slabs * per_slab, slab_bytes = 65536;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<2048>, R> b{&r};
    Array<char*> p{NoInit, n};
    for (char*& x : p)
        x = allocate_bytes(a);
    char* const q = allocate_bytes(b);
    auto empty_slab = [&](u32 k) {
        for (u32 i = k * per_slab; i < (k + 1) * per_slab; i++)
            a.deallocate(p[i]);
    };
    empty_slab(5);
    empty_slab(17);
    fm_assert(a.num_committed_slabs() == num_slabs);
    const u32 bump_offset = r.arena().bump_offset;
    void* arrays[3];
    arrays[0] = r.template allocate_array<16>(slab_bytes);
    arrays[1] = r.template allocate_array<16>(slab_bytes);
    fm_assert(a.num_committed_slabs() == num_slabs - 2 && r.arena().bump_offset == bump_offset);
    empty_slab(9);
    arrays[2] = r.template allocate_array<16>(slab_bytes);
    fm_assert(a.num_committed_slabs() == num_slabs - 3 && r.arena().bump_offset == bump_offset);
    for (void* x : arrays)
        r.template deallocate_array<16>(x, slab_bytes);
    for (u32 i = 0; i < n; i++)
        if (i / per_slab != 5 && i / per_slab != 9 && i / per_slab != 17)
            a.deallocate(p[i]);
    b.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

struct tag_emptied_slabs_given_back_at_threshold;

template<slab::thread_model Model>
void test_emptied_slabs_given_back_at_threshold()
{
    using R = slab::memory_resource<tag_emptied_slabs_given_back_at_threshold,
                                    without_guard_pages_or_superpages(Model)>;
    constexpr bool is_lock_free = Model != single_threaded;
    constexpr u32 per_slab = 64, slab_bytes = per_slab * 1024;
    constexpr u32 num_given_back = slab::detail::pool_constants::min_emptied_slab_bytes_to_give_back / slab_bytes;
    constexpr u32 num_slabs = num_given_back + 4, n = num_slabs * per_slab;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 1024, i);
    }
    const u64 num_extents_decommitted = r.arena().num_extents_decommitted;
    for (u32 i = 0; i < (num_given_back - 1) * per_slab; i++)
        a.deallocate(p[i]);
    if constexpr (!is_lock_free)
        fm_assert(a.num_committed_slabs() == num_slabs);
    for (u32 i = (num_given_back - 1) * per_slab; i < num_given_back * per_slab; i++)
        a.deallocate(p[i]);
    // Lock-free deallocation gives back nothing until an allocation merges the deallocated bits.
    // The allocation takes a buffer from the kept slab.
    char* const q = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == num_slabs - num_given_back + 1);
    fm_assert(r.arena().num_extents_decommitted > num_extents_decommitted);
    fm_assert(!is_page_committed(p[num_given_back / 2 * per_slab + per_slab / 2]));
    for (u32 i = num_given_back * per_slab; i < n; i++)
    {
        fm_assert(has_pattern(p[i], 1024, i));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_committed_slabs() == num_slabs - num_given_back + 1);
    a.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
void test_vector_growth_keeping_elements()
{
    using R = slab::memory_resource<tag_vector_growth_keeping_elements, Tunables>;
    using A = slab::std_allocator<u64, R>;
    constexpr u32 n = 20000;
    static_assert(n * sizeof(u64) > Tunables.max_slab_bytes);
    R r;
    {
        std::vector<u64, A> v{A{&r}};
        usize capacity = 0;
        u32 num_reallocations = 0;
        for (u32 i = 0; i < n; i++)
        {
            v.push_back((u64)i * 2654435761);
            if (v.capacity() != capacity)
            {
                capacity = v.capacity();
                num_reallocations++;
                for (u32 j = 0; j <= i; j++)
                    fm_assert(v[j] == (u64)j * 2654435761);
            }
        }
        fm_assert(num_reallocations >= 15);
    }
    fm_assert(num_allocated_16_byte_aligned_buffers(r) == 0);
}

template<slab::tunables Tunables>
void test_pools_of_types_with_one_rounded_size()
{
    using R = slab::memory_resource<tag_pools_of_types_with_one_rounded_size, Tunables>;
    constexpr bool has_pool_per_type = Tunables.has_pool_per_type;
    R r;
    const slab::allocator<same_size_a, R> a{&r};
    const slab::allocator<same_size_b, R> b{&r};
    const slab::allocator<test_object<96>, R> c{&r};
    slab::std_allocator<same_size_a, R> arrays{&r};
    slab::std_allocator<same_size_b, R> arrays_b{&r};
    same_size_a* const x = a.construct();
    same_size_b* const y = b.construct();
    char* const z = allocate_bytes(c);
    same_size_a* const w = arrays.allocate(2);
    same_size_b* const v = arrays_b.allocate(2);
    if constexpr (has_pool_per_type)
        fm_assert(a.num_allocated_buffers() == 1 && b.num_allocated_buffers() == 1 && c.num_allocated_buffers() == 1);
    else
        fm_assert(a.num_allocated_buffers() == 2 && b.num_allocated_buffers() == 2 && c.num_allocated_buffers() == 3);
    fm_assert(r.template num_allocated_buffers<48, 16>() == (has_pool_per_type ? 0u : 2u));
    fm_assert(r.template num_allocated_buffers<96, 16>() == (has_pool_per_type ? 2u : 3u));
    write_pattern(reinterpret_cast<char*>(w), 96, 7);
    write_pattern(reinterpret_cast<char*>(v), 96, 11);
    fm_assert(has_pattern(reinterpret_cast<const char*>(w), 96, 7));
    arrays_b.deallocate(v, 2);
    fm_assert(has_pattern(reinterpret_cast<const char*>(w), 96, 7));
    arrays.deallocate(w, 2);
    c.deallocate(z);
    b.destroy(y);
    a.destroy(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0 && c.num_allocated_buffers() == 0);
    fm_assert(r.template num_allocated_buffers<96, 16>() == 0);
}

template<u32... I>
void test_pool_per_type_index_used_by_second_resource(std::integer_sequence<u32, I...>)
{
    using R = slab::memory_resource<tag_pool_per_type_index_used_by_second_resource,
                                   with_pool_per_type(single_threaded)>;
    constexpr u32 last = sizeof...(I) - 1;
    using L = distinct_16_byte_object<last>;
    R r1, r2;
    const std::tuple a1{slab::allocator<distinct_16_byte_object<I>, R>{&r1}...};
    const std::tuple a2{slab::allocator<distinct_16_byte_object<I>, R>{&r2}...};
    void* const p[] = {std::get<I>(a1).allocate()...};
    fm_assert(slab::detail::pool_per_type_index<L> != (u32)-1);
    fm_assert(((std::get<I>(a1).num_allocated_buffers() == 1) && ...));
    void* const v = r2.allocate<16, 8>();
    fm_assert(((std::get<I>(a2).num_allocated_buffers() == 0) && ...));
    void* const q = std::get<last>(a2).allocate();
    fm_assert(((std::get<I>(a2).num_allocated_buffers() == (I == last ? 1u : 0u)) && ...));
    fm_assert(r1.num_allocated_buffers<16, 8>() == 0 && r2.num_allocated_buffers<16, 8>() == 1);
    std::get<last>(a2).deallocate(q);
    r2.deallocate<16, 8>(v);
    (std::get<I>(a1).deallocate(p[I]), ...);
    fm_assert(((std::get<I>(a1).num_allocated_buffers() == 0) && ...));
}

template<typename T, typename R>
void check_std_allocator_objects(R& r, u32 serial)
{
    constexpr u32 n = 67;
    slab::std_allocator<T, R> a{&r};
    const slab::allocator<T, R> s{&r};
    T* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = a.allocate(1);
        write_pattern(reinterpret_cast<char*>(p[i]), sizeof(T), serial * n + i);
    }
    fm_assert(s.num_allocated_buffers() == n);
    for (u32 i = 0; i < n; i += 2)
        a.deallocate(p[i], 1);
    fm_assert(s.num_allocated_buffers() == n / 2);
    for (u32 i = 1; i < n; i += 2)
        fm_assert(has_pattern(reinterpret_cast<const char*>(p[i]), sizeof(T), serial * n + i));
    for (u32 i = 0; i < n; i += 2)
    {
        p[i] = a.allocate(1);
        write_pattern(reinterpret_cast<char*>(p[i]), sizeof(T), serial * n + i);
    }
    for (u32 i = 0; i < n; i++)
        fm_assert(has_pattern(reinterpret_cast<const char*>(p[i]), sizeof(T), serial * n + i));
    for (u32 i = n; i-- > 0; )
        a.deallocate(p[i], 1);
    fm_assert(s.num_allocated_buffers() == 0);
}

template<slab::thread_model Model, usize... I>
void test_std_allocator_objects_at_each_bitmap_word_count(std::index_sequence<I...>)
{
    using R = slab::memory_resource<tag_std_allocator_objects_at_each_bitmap_word_count, with_pool_per_type(Model)>;
    static_assert(((R::template pool_constants<(usize)16 << I, 1>.num_bitmap_words_per_slab == 64u >> I) && ...));
    R r;
    (check_std_allocator_objects<test_object<(usize)16 << I>>(r, (u32)I), ...);
}


struct tag_array_size_classes_with_slab_limit;
struct tag_decommitted_free_extents;

template<u32 MaxSlabBytes, slab::thread_model Model, usize Align>
void test_array_size_classes_with_slab_limit()
{
    constexpr slab::tunables tunables{.max_slab_bytes = MaxSlabBytes, .thread_model = Model,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_array_size_classes_with_slab_limit, tunables>;
    static_assert(R::template array_size_class_index<Align>(32768) ==
                  R::size_class_index(slab::detail::array_size_class_bytes(32768, Align), Align));
    R r;
    constexpr u32 sizes[] = {3585, 4097, 8192, 8193, 16385, 32768, 32769};
    char* p[std::size(sizes)];
    u32 num_extents = 0;
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        p[i] = static_cast<char*>(r.template allocate_array<Align>(sizes[i]));
        fm_assert((uptr)p[i] % Align == 0);
        num_extents += sizes[i] > slab::detail::max_array_size_class_bytes ||
                       slab::detail::array_size_class_bytes(sizes[i], Align) > MaxSlabBytes;
        fm_assert(r.arena().num_allocated_array_extents == num_extents);
        write_pattern(p[i], sizes[i], i + 193);
    }
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        fm_assert(has_pattern(p[i], sizes[i], i + 193));
        r.template deallocate_array<Align>(p[i], sizes[i]);
    }
    fm_assert(r.arena().num_allocated_array_extents == 0);
}

template<slab::thread_model Model, bool HasSuperpages>
void test_decommitted_free_extents()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 256 << 20,
                                      .max_array_extent_bytes = 32 << 20,
                                      .bytes_until_superpages = HasSuperpages ? 1 << 20 : slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<tag_decommitted_free_extents, tunables>;
    // freed_later's extent is larger than freed's, so the allocations below take freed's decommitted pages.
    constexpr u32 live_bytes = 1 << 20, free_bytes = 24 << 20, later_free_bytes = 25 << 20;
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
    fm_assert(num_decommitted_pages >= 16);
    fm_assert(has_pattern(before, live_bytes, 193) && has_pattern(after, live_bytes, 199));
    write_pattern(small, 65536, 211);
    r.template deallocate_array<16>(small, 65536);
    char* const reused = static_cast<char*>(r.template allocate_array<8192>(free_bytes));
    fm_assert((uptr)reused % 8192 == 0);
    write_pattern(reused, free_bytes, 223);
    fm_assert(has_pattern(reused, free_bytes, 223));
#ifdef _WIN32
    if (r.arena().bytes_until_superpages != slab::tunables::no_superpages)
    {
        check_large_page_backing(reused + (2 << 20));
        check_large_page_backing(reused + free_bytes - 1);
    }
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

template<slab::tunables Tunables>
void test_buffer_index_from_multiplier()
{
    for (u32 bytes = 16; bytes <= Tunables.max_slab_bytes; bytes += 16)
    {
        const slab::detail::pool_constants P{bytes, 16, Tunables};
        for (u32 i = 0; i < P.num_buffers_per_slab; i++)
            fm_assert((u32)((u64{i} * P.buffer_bytes * P.buffer_index_multiplier) >> 32) == i);
    }
}

template<slab::thread_model Model>
void test_array_extent_freed_twice()
{
    using R = slab::memory_resource<tag_array_extent_freed_twice, without_guard_pages(Model)>;
    R r;
    void* const p = r.template allocate_array<16>(65536);
    r.template deallocate_array<16>(p, 65536);
    r.template deallocate_array<16>(p, 65536);
}

template<slab::thread_model Model>
void test_buffer_freed_twice()
{
    using R = slab::memory_resource<tag_buffer_freed_twice, without_guard_pages(Model)>;
    R r;
    void* const p = r.template allocate<16, 16>();
    [[maybe_unused]] void* const q = r.template allocate<16, 16>();
    r.template deallocate<16, 16>(p);
    r.template deallocate<16, 16>(p);
    // Frees q only where needed to leave no allocated buffer, so destroy_pool() can't abort in place of the
    // double-free check. multi_threaded counts p's two frees as one.
    if constexpr (Model == multi_threaded)
        r.template deallocate<16, 16>(q);
}

template<u32 Size>
void test_buffer_freed_again_after_merge()
{
    using R = slab::memory_resource<tag_buffer_freed_again_after_merge, without_guard_pages(multi_threaded)>;
    // Each size takes its own branch of merge_deallocated_bits().
    static_assert(R::template pool_constants<16, 16>.num_bitmap_words_per_slab > 1);
    static_assert(R::template pool_constants<1024, 16>.num_bitmap_words_per_slab == 1);
    R r;
    void* const p = r.template allocate<Size, 16>();
    [[maybe_unused]] void* const q = r.template allocate<Size, 16>();
    r.template deallocate<Size, 16>(p);
    // num_allocated_buffers() merges the deallocation bitmap into the free bitmap.
    fm_assert((r.template num_allocated_buffers<Size, 16>() == 1));
    r.template deallocate<Size, 16>(p);
    (void)r.template num_allocated_buffers<Size, 16>();
}

} // namespace

void Test::test_slab_buffer_freed_twice_single_threaded()
{
    test_buffer_freed_twice<single_threaded>();
}

void Test::test_slab_buffer_freed_twice_multi_threaded()
{
    test_buffer_freed_twice<multi_threaded>();
}

void Test::test_slab_16_byte_buffer_freed_again_after_merge()
{
    test_buffer_freed_again_after_merge<16>();
}

void Test::test_slab_1024_byte_buffer_freed_again_after_merge()
{
    test_buffer_freed_again_after_merge<1024>();
}

void Test::test_slab_array_extent_freed_twice_single_threaded()
{
    test_array_extent_freed_twice<single_threaded>();
}

void Test::test_slab_array_extent_freed_twice_multi_threaded()
{
    test_array_extent_freed_twice<multi_threaded>();
}

void Test::test_slab_allocator()
{
    test_ascending_order();
    test_slab_boundary();
    test_freed_subset();
    test_pool_keeps_one_empty_slab();
    test_pool_keeps_empty_slabs_until_arena_grows();
#if defined _WIN32 || defined __linux__
    test_given_back_slabs_reused();
#endif
    test_pool_shared_by_rounded_size();
    test_alignment_and_large_types();
    test_construct_and_destroy();
    test_poisoning();
    test_slabs_sharing_words();
    test_nonfull_slab_bitmap_growth<single_threaded>();
    test_nonfull_slab_bitmap_growth<single_allocating_thread>();
    test_nonfull_slab_bitmap_growth<multi_threaded>();
    test_freed_subset_after_header_growth<single_threaded>(2200000, 300000);
    test_freed_subset_after_header_growth<single_allocating_thread>(2200000, 300000);
    test_slabs_of_two_pools_end_to_end();
    test_deallocation_at_boundary_inside_unit<single_threaded>();
    test_deallocation_at_boundary_inside_unit<single_allocating_thread>();
    test_deallocation_at_boundary_inside_unit<multi_threaded>();
    test_aligned_pools_after_16_aligned_slab();
    test_merge_of_several_slabs<single_threaded>();
    test_merge_of_several_slabs<single_allocating_thread>();
    test_merge_of_several_slabs<multi_threaded>();
    test_deallocation_far_below_lowest_nonfull_slab<single_threaded>();
    test_deallocation_far_below_lowest_nonfull_slab<single_allocating_thread>();
    test_deallocation_far_below_lowest_nonfull_slab<multi_threaded>();
    test_slabs_of_one_word_and_of_4096_buffers<single_threaded>();
    test_slabs_of_one_word_and_of_4096_buffers<single_allocating_thread>();
    test_slabs_of_one_word_and_of_4096_buffers<multi_threaded>();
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
    test_threads_creating_slabs_past_bytes_until_superpages();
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
    test_allocator_and_resource_share_pools<slab::tunables{.has_pool_per_type = false}>();
    test_allocator_and_resource_share_pools<without_pool_per_type(single_threaded)>();
    test_std_allocator<slab::tunables{}>();
    test_std_allocator<without_guard_pages(single_threaded)>();
    test_std_containers<slab::tunables{}>();
    test_std_containers<slab::tunables{.has_pool_per_type = false}>();
    test_std_containers<without_guard_pages(single_threaded)>();
    test_std_containers<without_pool_per_type(single_threaded)>();
    test_destroying_after_lock_free_deallocation();
    test_alignment_above_4096();
    test_64_byte_alignment<without_guard_pages(single_threaded)>();
    test_64_byte_alignment<without_pool_per_type(single_threaded)>();
    test_64_byte_alignment<slab::tunables{.buffer_source = slab::buffer_source::guard_pages}>();
    test_64_byte_alignment<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_64_byte_alignment<with_arrays_mapped_above_largest_slab>();
    test_guard_pages_in_slab_allocator();
    test_operator_new_in_slab_allocator();
    test_operator_new_large_buffers<single_threaded, 1>();
    test_operator_new_large_buffers<single_threaded, 8192>();
    test_operator_new_large_buffers<single_allocating_thread, 1>();
    test_operator_new_large_buffers<single_allocating_thread, 8192>();
    test_operator_new_large_buffers<multi_threaded, 1>();
    test_operator_new_large_buffers<multi_threaded, 8192>();
#if defined _WIN32 || defined __linux__
    test_pool_pointer_pages_committed_as_size_classes_get_used();
    test_pools_without_slabs_reserving_no_memory();
#endif
    test_slab_given_back_to_pool_of_other_size();
    test_freed_extent_merging_with_both_neighbours();
    test_slab_index_reused_with_other_extent<true>();
    test_slab_index_reused_with_other_extent<false>();
    test_rest_below_4_kib_staying_inside_slab();
    test_pools_taking_back_their_given_back_slabs();
    test_64_byte_pool_slab_after_48_byte_pool_slab();
    test_4096_aligned_pool_taking_padding_from_free_extent();
    test_8192_aligned_pool_leaving_front_of_free_extent();
    test_free_extents_staying_in_their_resource();
    test_array_size_classes_with_slab_limit<8192, single_threaded, 16>();
    test_array_size_classes_with_slab_limit<9000, single_allocating_thread, 16>();
    test_array_size_classes_with_slab_limit<65536, multi_threaded, 8192>();
    test_release_unused_memory<single_threaded>();
    test_release_unused_memory<single_allocating_thread>();
    test_release_unused_memory<multi_threaded>();
    test_release_unused_memory_decommitting_extent_under_64_kib<single_threaded>();
    test_release_unused_memory_decommitting_extent_under_64_kib<single_allocating_thread>();
    test_release_unused_memory_decommitting_extent_under_64_kib<multi_threaded>();
    test_decommitted_free_extents<single_threaded, false>();
    test_decommitted_free_extents<single_threaded, true>();
    test_decommitted_free_extents<single_allocating_thread, false>();
    test_decommitted_free_extents<single_allocating_thread, true>();
    test_decommitted_free_extents<multi_threaded, false>();
    test_decommitted_free_extents<multi_threaded, true>();
    test_reused_free_memory_postpones_decommitting<single_threaded>();
    test_reused_free_memory_postpones_decommitting<single_allocating_thread>();
    test_reused_free_memory_postpones_decommitting<multi_threaded>();
    test_arrays_at_size_class_boundaries();
    test_arrays_of_each_size_class_through_std_allocator<single_threaded>();
    test_arrays_of_each_size_class_through_std_allocator<single_allocating_thread>();
    test_arrays_of_two_sizes_sharing_pool<without_guard_pages(single_threaded)>();
    test_arrays_of_two_sizes_sharing_pool<slab::tunables{.buffer_source = slab::buffer_source::guard_pages}>();
    test_arrays_of_two_sizes_sharing_pool<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_freed_array_extent_merging_and_serving_slab();
    test_arena_counting_allocated_array_extents<single_threaded>();
    test_arena_counting_allocated_array_extents<single_allocating_thread>();
    test_arena_counting_allocated_array_extents<multi_threaded>();
    test_array_extent_pending_until_next_extent<single_allocating_thread>();
    test_array_extent_pending_until_next_extent<multi_threaded>();
    test_free_extent_of_more_than_4_mib();
    test_2_mib_array_at_8192_alignment_from_free_extent();
    test_arrays_above_largest_slab();
    test_freed_1_mib_array_extent_reused<single_threaded>();
    test_freed_1_mib_array_extent_reused<single_allocating_thread>();
    test_freed_1_mib_array_extent_reused<multi_threaded>();
    test_free_extent_ending_at_bump_offset_extended<single_threaded>();
    test_free_extent_ending_at_bump_offset_extended<single_allocating_thread>();
    test_free_extent_ending_at_bump_offset_extended<multi_threaded>();
    test_uncoalesced_array_extents_fitting_behind_list_head();
    test_slabs_of_pool_that_stopped_allocating_reused<single_threaded, false>();
    test_slabs_of_pool_that_stopped_allocating_reused<single_threaded, true>();
    test_slabs_of_pool_that_stopped_allocating_reused<single_allocating_thread, false>();
    test_slabs_of_pool_that_stopped_allocating_reused<single_allocating_thread, true>();
    test_slabs_of_pool_that_stopped_allocating_reused<multi_threaded, false>();
    test_slabs_of_pool_that_stopped_allocating_reused<multi_threaded, true>();
    test_one_array_per_size_class_reusing_one_slab<single_threaded, false>();
    test_one_array_per_size_class_reusing_one_slab<single_threaded, true>();
    test_one_array_per_size_class_reusing_one_slab<single_allocating_thread, false>();
    test_one_array_per_size_class_reusing_one_slab<single_allocating_thread, true>();
    test_one_array_per_size_class_reusing_one_slab<multi_threaded, false>();
    test_one_array_per_size_class_reusing_one_slab<multi_threaded, true>();
    test_emptied_slabs_reused_by_arrays<single_threaded>();
    test_emptied_slabs_reused_by_arrays<single_allocating_thread>();
    test_emptied_slabs_reused_by_arrays<multi_threaded>();
    test_emptied_slabs_given_back_at_threshold<single_threaded>();
    test_emptied_slabs_given_back_at_threshold<single_allocating_thread>();
    test_emptied_slabs_given_back_at_threshold<multi_threaded>();
    test_vector_growth_keeping_elements<slab::tunables{}>();
    test_vector_growth_keeping_elements<without_guard_pages(single_threaded)>();
    test_vector_growth_keeping_elements<with_arrays_mapped_above_largest_slab>();
    test_pools_of_types_with_one_rounded_size<without_pool_per_type(single_threaded)>();
    test_pools_of_types_with_one_rounded_size<with_pool_per_type(single_threaded)>();
    test_pools_of_types_with_one_rounded_size<with_pool_per_type(multi_threaded)>();
    test_pools_of_types_with_one_rounded_size<with_pool_per_type(single_threaded, slab::buffer_source::guard_pages)>();
    test_pool_per_type_index_used_by_second_resource(std::make_integer_sequence<u32, 16>{});
    test_std_allocator_objects_at_each_bitmap_word_count<single_threaded>(std::make_index_sequence<7>{});
    test_std_allocator_objects_at_each_bitmap_word_count<single_allocating_thread>(std::make_index_sequence<7>{});
    test_std_allocator_objects_at_each_bitmap_word_count<multi_threaded>(std::make_index_sequence<7>{});
    test_buffer_index_from_multiplier<slab::tunables{}>();
    test_buffer_index_from_multiplier<slab::tunables{.max_slab_bytes = 2 << 20}>();
    test_slab_global_std_allocator();
}

} // namespace floormat
