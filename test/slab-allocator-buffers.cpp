#include "slab-allocator-tests.hpp"
#include <cr/Algorithms.h>
#include <cr/Array.h>
#if fm_LSAN
#include <sanitizer/lsan_interface.h>
#endif

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

// Returns true when thread_model's default tunables put num_buffers buffer_bytes-byte buffers in a slab_bytes-byte
// slab.
constexpr bool has_slab_size(u32 buffer_bytes, u32 num_buffers, u32 slab_bytes,
                             slab::thread_model thread_model = single_threaded)
{
    const slab::detail::pool_constants P{buffer_bytes, 16, slab::tunables{.thread_model = thread_model}};
    return P.buffer_bytes == buffer_bytes && P.num_buffers_per_slab == num_buffers && P.slab_bytes == slab_bytes;
}

static_assert(has_slab_size(16, 4096, 65536));
static_assert(has_slab_size(48, 4096, 196608));
static_assert(has_slab_size(6000, 43, 258000));
static_assert(has_slab_size(7184, 36, 258624));
static_assert(has_slab_size(40960, 6, 245760));
static_assert(has_slab_size(262144, 1, 262144));
static_assert(has_slab_size(64, 4096, 262144, multi_threaded));
static_assert(has_slab_size(8192, 32, 262144, multi_threaded));
static_assert(has_slab_size(8208, 7, 57456, multi_threaded));
static_assert(has_slab_size(65536, 1, 65536, multi_threaded));
static_assert(slab::memory_resource<void, slab::tunables{.thread_model = multi_threaded}>::
              size_class_index(65552, 16) == (u32)-1);
static_assert(slab::detail::pool_constants{7172, 4, slab::tunables{}}.buffer_bytes == 7184);
static_assert(slab::detail::pool_constants{48, 16, slab::tunables{}}.num_bitmap_words_per_slab == 64);
static_assert(slab::detail::pool_constants{6000, 16, slab::tunables{}}.num_bitmap_words_per_slab == 1);
static_assert(slab::detail::pool_constants{1, 1, slab::tunables{}}.buffer_bytes == 16);
static_assert(slab::detail::pool_constants{1, 1, slab::tunables{}}.max_slabs == (sizeof(void*) == 8 ? 1048575 : 4096));
static_assert(slab::detail::pool_constants{1, 1, slab::tunables{.max_first_slab_bytes = 8 << 10}}.max_slabs ==
              (sizeof(void*) == 8 ? 1048576 : 4096));

struct alignas(64) aligned_object { char bytes[80]; };
struct alignas(64) object_aligned_64 { char bytes[192]; };
struct alignas(8192) object_aligned_8192 { char bytes[3 * 8192]; };
static_assert(can_allocate_object<slab::allocator<object_aligned_8192, default_resource>>);

#ifndef _WIN32
// Clang and MSVC reject alignas above 8192 on Windows.
struct alignas(16384) object_aligned_16384 { char bytes[16384]; };
static_assert(!can_allocate_object<slab::allocator<object_aligned_16384, default_resource>>);
static_assert(!can_destroy<slab::allocator<object_aligned_16384, default_resource>, object_aligned_16384>);
#endif

[[fm_noinline]] void test_ascending_order()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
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

[[fm_noinline]] void test_slab_boundary()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    constexpr auto P = R::pool_constants<48, 1>;
    constexpr u32 first_buffer_of_slab_1 = num_buffers_in_slabs(P, 1), n = num_buffers_in_slabs(P, 2);
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    a.deallocate(p[first_buffer_of_slab_1]);
    a.deallocate(p[first_buffer_of_slab_1 - 1]);
    fm_assert(a.num_allocated_buffers() == n - 2);
    p[first_buffer_of_slab_1 - 1] = allocate_bytes(a);
    p[first_buffer_of_slab_1] = allocate_bytes(a);
    check_buffers(p, 48);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_freed_subset()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<24>, R> a{&r};
    constexpr u32 n = 10000;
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
    fm_assert(num_freed > n / 5 && num_freed < 3 * n / 10);
    Utility::copy(freed.prefix(num_freed), order.prefix(num_freed));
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

[[fm_noinline]] void test_pool_keeps_one_empty_slab()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr auto P = R::pool_constants<1024, 1>;
    constexpr u32 n = num_buffers_in_slabs(P, 3);
    char* p[n + 1];
    for (u32 i = 0; i < n; i++)
        p[i] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == 3);
    for (u32 k = 0; k < 3; k++)
    {
        for (u32 i = num_buffers_in_slabs(P, k); i < num_buffers_in_slabs(P, k + 1); i++)
            a.deallocate(p[i]);
        fm_assert(a.num_committed_slabs() == (k == 0 ? 3 : 3 - k));
    }
    // The pool kept slab 0.
    for (u32 i = 0; i <= P.num_buffers_in_first_slab; i++)
        p[i] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == 2);
    for (u32 i = 0; i <= P.num_buffers_in_first_slab; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_committed_slabs() == 1);
    fm_assert(a.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_pool_keeps_empty_slabs_until_arena_grows()
{
    using R = slab::memory_resource<void,
                                    slab::tunables{.max_first_slab_bytes = 64 << 10,
                                                   .buffer_source = slab::buffer_source::slabs,
                                                   .is_empty_slab_given_back = false,
                                                   .emptied_slab_byte_reclaim_threshold = 0}>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr auto P = R::pool_constants<1024, 1>;
    constexpr u32 n = num_buffers_in_slabs(P, 3), bytes_of_slabs = P.first_slab_bytes + 2 * P.slab_bytes;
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
    void* const q = r.allocate_array<16>(bytes_of_slabs);
    fm_assert(a.num_committed_slabs() == 0 && r.arena().bump_offset == bump_offset);
    r.deallocate_array<16>(q, bytes_of_slabs);
    p[0] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);
    a.deallocate(p[0]);
    fm_assert(a.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_given_back_slabs_reused()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    constexpr u32 n = 128;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    char* freed_buffers[n];
    for (char*& x : freed_buffers)
        x = allocate_bytes(a);
    for (char* x : freed_buffers)
        a.deallocate(x);
    const auto& s = *r.pool_state<1024, 1, test_object<1024>>();
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
    fm_assert(s.num_slabs_created == 2 && s.num_given_back_slabs == 1);
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        fm_assert(p[i] == freed_buffers[i]);
        write_pattern(p[i], 1024, i);
    }
    fm_assert(s.num_slabs_created == 2 && s.num_given_back_slabs == 0);
    check_buffers(p, 1024);
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(has_pattern(p[i], 1024, i));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_pool_shared_by_rounded_size()
{
    using R = slab::memory_resource<void, without_pool_per_type(single_threaded)>;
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

[[fm_noinline]] void test_alignment_and_large_types()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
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
    constexpr u32 num_buffers = R::pool_constants<8200, 1>.num_buffers_in_first_slab + 1;
    char* q[num_buffers];
    for (u32 i = 0; i < num_buffers; i++)
    {
        q[i] = allocate_bytes(b);
        q[i][0] = (char)(i + 61);
        q[i][8199] = (char)(i + 67);
    }
    check_buffers(q, 8200);
    for (u32 i = 0; i < num_buffers; i++)
    {
        fm_assert(q[i][0] == (char)(i + 61) && q[i][8199] == (char)(i + 67));
        b.deallocate(q[i]);
    }
    fm_assert(b.num_allocated_buffers() == 0);

    constexpr u32 max_slab_bytes = R::tunables.max_slab_bytes;
    const slab::allocator<test_object<max_slab_bytes>, R> c{&r};
    char* const s = allocate_bytes(c);
    char* const t = allocate_bytes(c);
    s[max_slab_bytes - 1] = 71;
    t[0] = 73;
    fm_assert(s[max_slab_bytes - 1] == 71 && t[0] == 73);
    c.deallocate(s);
    c.deallocate(t);
    fm_assert(c.num_allocated_buffers() == 0 && c.num_committed_slabs() == 1);
}

[[fm_noinline]] void test_poisoning()
{
#if fm_ASAN
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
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

[[fm_noinline]] void test_slabs_sharing_words()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<7168>, R> a{&r};
    constexpr auto P = R::pool_constants<7168, 1>;
    constexpr u32 num_slabs = 18, n = num_buffers_in_slabs(P, num_slabs);
    Array<char*> p{NoInit, n};
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    fm_assert(a.num_committed_slabs() == num_slabs);

    for (u32 slab = 12; slab >= 5; slab--)
        for (u32 k = P.num_buffers_per_slab; k-- > 1; )
            a.deallocate(p[num_buffers_in_slabs(P, slab) + k]);
    fm_assert(a.num_committed_slabs() == num_slabs);
    fm_assert(a.num_allocated_buffers() == n - 8 * (P.num_buffers_per_slab - 1));
    for (u32 slab = 5; slab <= 12; slab++)
        for (u32 k = 1; k < P.num_buffers_per_slab; k++)
            p[num_buffers_in_slabs(P, slab) + k] = allocate_bytes(a);
    fm_assert(a.num_committed_slabs() == num_slabs);

    check_buffers(p, 7168);
    for (u32 i = 0; i < n; i++)
        a.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_nonfull_slab_bitmap_growth()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<32768>, R> a{&r};
    constexpr auto P = R::template pool_constants<32768, 1>;
    // A page of the bitmap's lowest level covers 128 MiB of the arena, so these slabs span two of its pages.
    constexpr u32 num_slabs = (128 << 20) / P.slab_bytes + 52, n = num_buffers_in_slabs(P, num_slabs);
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
            freed[num_freed++] = num_buffers_in_slabs(P, i) + 1;
    Utility::copy(freed.prefix(num_freed), order.prefix(num_freed));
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
[[fm_noinline]] void test_freed_subset_after_header_growth(u32 n, u32 num_freed)
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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
    fm_assert(r.num_allocated_buffers() == n - num_freed);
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

[[fm_noinline]] void test_slabs_of_two_pools_end_to_end()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<6000>, R> a{&r};
    const slab::allocator<test_object<7184>, R> b{&r};
    constexpr u32 a_bytes = 6000, b_bytes = 7184;
    constexpr auto Pa = R::pool_constants<a_bytes, 1>, Pb = R::pool_constants<b_bytes, 1>;
    constexpr u32 num_a = num_buffers_in_slabs(Pa, 2), num_b = num_buffers_in_slabs(Pb, 2), n = num_a + num_b;
    char* p[n];
    bool is_from_b[n];
    u32 num_allocated = 0;
    for (u32 k = 0; k < 4; k++)
    {
        const bool is_b = k % 2 == 1;
        const auto& P = is_b ? Pb : Pa;
        const u32 num_buffers = k < 2 ? P.num_buffers_in_first_slab : P.num_buffers_per_slab;
        const u32 bytes = is_b ? b_bytes : a_bytes;
        for (u32 i = 0; i < num_buffers; i++)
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
    constexpr u32 last_buffer_of_a0 = Pa.num_buffers_in_first_slab - 1;
    constexpr u32 last_buffer_of_b0 = last_buffer_of_a0 + Pb.num_buffers_in_first_slab;
    constexpr u32 last_buffer_of_a1 = last_buffer_of_b0 + Pa.num_buffers_per_slab;
    constexpr u32 boundaries[3][2] = {{last_buffer_of_a0, last_buffer_of_a0 + 1},
                                      {last_buffer_of_b0, last_buffer_of_b0 + 1},
                                      {last_buffer_of_a1, last_buffer_of_a1 + 1}};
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
    fm_assert(a.num_allocated_buffers() == num_a - 2 && b.num_allocated_buffers() == num_b - 1);
    p[boundaries[0][0]] = allocate_bytes(a);
    p[boundaries[1][1]] = allocate_bytes(a);
    p[boundaries[2][1]] = allocate_bytes(b);
    for (u32 j = 0; j < n; j++)
        deallocate_at(j);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_deallocation_at_boundary_inside_unit()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    const slab::allocator<test_object<16>, R> b{&r};
    constexpr u32 num_buffers_per_slab_of_a = 1365, num_buffers_per_slab_of_b = 4096;
    Array<char*> p{NoInit, num_buffers_per_slab_of_a + 1}, q{NoInit, num_buffers_per_slab_of_b};
    for (u32 i = 0; i < num_buffers_per_slab_of_a; i++)
        p[i] = allocate_bytes(a);
    for (u32 i = 0; i < num_buffers_per_slab_of_b; i++)
        q[i] = allocate_bytes(b);
    p[num_buffers_per_slab_of_a] = allocate_bytes(a);

    // b's slab begins in 4 KiB unit 15, where a's slab 0 ends. a's slab 1 begins in unit 31, where b's slab ends.
    a.deallocate(p[num_buffers_per_slab_of_a - 1]);
    b.deallocate(q[0]);
    b.deallocate(q[num_buffers_per_slab_of_b - 1]);
    a.deallocate(p[num_buffers_per_slab_of_a]);
    fm_assert(a.num_allocated_buffers() == num_buffers_per_slab_of_a - 1 &&
              b.num_allocated_buffers() == num_buffers_per_slab_of_b - 2);
    p[num_buffers_per_slab_of_a - 1] = allocate_bytes(a);
    p[num_buffers_per_slab_of_a] = allocate_bytes(a);
    q[0] = allocate_bytes(b);
    q[num_buffers_per_slab_of_b - 1] = allocate_bytes(b);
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

[[fm_noinline]] void test_aligned_pools_after_16_aligned_slab()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    static_assert(R::pool_constants<48, 1>.first_slab_bytes == 65520);
    static_assert(R::pool_constants<16, 1>.slab_bytes == 65536);
    static_assert(R::pool_constants<192, 64>.num_buffers_in_first_slab == 341);
    static_assert(R::pool_constants<192, 64>.first_slab_bytes == 65472);
    static_assert(R::pool_constants<4096, 4096>.num_buffers_in_first_slab == 16);
    static_assert(R::pool_constants<24576, 8192>.num_buffers_in_first_slab == 2);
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
[[fm_noinline]] void test_buffers_of_several_slabs_reused()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr auto P = R::template pool_constants<1024, 1>;
    constexpr u32 n = num_buffers_in_slabs(P, 8), first_buffer_of_slab_2 = num_buffers_in_slabs(P, 2);
    constexpr u32 first_buffer_of_slab_4 = num_buffers_in_slabs(P, 4);
    constexpr u32 first_buffer_of_slab_6 = num_buffers_in_slabs(P, 6);
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
    }
    constexpr u32 freed[] = {first_buffer_of_slab_6 + 5, first_buffer_of_slab_2 + 9, n - 1, 5,
                             first_buffer_of_slab_2 + 40, first_buffer_of_slab_4};
    constexpr u32 freed_in_sorted_order[] = {5, first_buffer_of_slab_2 + 9, first_buffer_of_slab_2 + 40,
                                              first_buffer_of_slab_4, first_buffer_of_slab_6 + 5, n - 1};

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
[[fm_noinline]] void test_deallocation_far_below_lowest_nonfull_slab()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    constexpr auto P = R::template pool_constants<1024, 1>;
    constexpr u32 num_slabs = (300 << 16) / P.slab_bytes + 1, n = num_buffers_in_slabs(P, num_slabs) - 1;
    constexpr u32 buffer_in_slab_1 = num_buffers_in_slabs(P, 1) + 9, far_below = num_buffers_in_slabs(P, 3) + 17;
    Array<char*> p{NoInit, n};
    for (char*& x : p)
        x = allocate_bytes(a);
    char* const freed_far_below = p[far_below], * const last_slab_free_buffer = p[n - 1] + 1024;
    a.deallocate(freed_far_below);
    p[far_below] = allocate_bytes(a);
    char* const extra = allocate_bytes(a);
    fm_assert(p[far_below] == freed_far_below);
    // Under multi_threaded, extra comes from the thread cache.
    if constexpr (Model == single_threaded)
        fm_assert(extra == last_slab_free_buffer);
    check_buffers(p, 1024);
    write_pattern(extra, 1024, 193);
    char* const freed_in_slab_1 = p[buffer_in_slab_1];
    a.deallocate(freed_in_slab_1);
    p[buffer_in_slab_1] = allocate_bytes(a);
    fm_assert(p[buffer_in_slab_1] == freed_in_slab_1);
    check_buffers(p, 1024);
    fm_assert(has_pattern(extra, 1024, 193) && a.num_allocated_buffers() == n + 1);
    a.deallocate(extra);
    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_slabs_of_one_word_and_of_4096_buffers()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    static_assert(R::template pool_constants<6000, 1>.num_bitmap_words_per_slab == 1);
    static_assert(R::template pool_constants<16, 1>.num_buffers_per_slab == 4096);
    R r;
    const slab::allocator<test_object<6000>, R> a{&r};
    const slab::allocator<test_object<16>, R> b{&r};
    constexpr auto Pa = R::template pool_constants<6000, 1>;
    constexpr u32 num_a = num_buffers_in_slabs(Pa, 2) + 5, first_buffer_of_slab_1 = num_buffers_in_slabs(Pa, 1);
    constexpr u32 num_buffers_per_slab_of_b = 4096, num_b = 2 * num_buffers_per_slab_of_b + 3;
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

    for (u32 i : {num_a - 1, 0u, first_buffer_of_slab_1 + 3, first_buffer_of_slab_1 - 1})
        a.deallocate(p[i]);
    for (u32 i : {8194u, 4095u, 0u, 63u, 4096u, 64u, 2000u})
        b.deallocate(q[i]);
    fm_assert(a.num_allocated_buffers() == num_a - 4 && b.num_allocated_buffers() == num_b - 7);
    for (u32 i : {0u, first_buffer_of_slab_1 - 1, first_buffer_of_slab_1 + 3, num_a - 1})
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

template<slab::tunables Tunables>
[[fm_noinline]] void test_buffer_index_from_multiplier()
{
    for (u32 bytes = 16; bytes <= Tunables.max_slab_bytes; bytes += 16)
    {
        const slab::detail::pool_constants P{bytes, 16, Tunables};
        for (u32 i = 0; i < P.num_buffers_per_slab; i++)
            fm_assert((u32)((u64{i} * P.buffer_bytes * P.buffer_index_multiplier) >> 32) == i);
    }
}

[[fm_noinline]] void test_leak_sanitizer_scans_buffers()
{
#if fm_LSAN
    using R = slab::memory_resource<void, with_arrays_mapped_above_largest_slab>;
    using G = slab::memory_resource<void, without_pool_per_type(single_threaded, slab::buffer_source::guard_pages)>;
    constexpr usize large_buffer_bytes = with_arrays_mapped_above_largest_slab.max_array_extent_bytes + 16;
    R r;
    G g;
    void** const buffers[] = {
        static_cast<void**>(r.allocate<16, 16>()),
        static_cast<void**>(r.allocate_array<16>(large_buffer_bytes)),
        static_cast<void**>(g.allocate<16, 16>()),
    };
    // A copy of a heap block's address in this thread's stack or registers would hide its leak.
    run_threads<1>([&](u32) {
        for (void** buffer : buffers)
            *buffer = ::operator new(48);
    });
    fm_assert(__lsan_do_recoverable_leak_check() == 0);
    for (void** buffer : buffers)
        ::operator delete(*buffer);
    r.deallocate<16, 16>(buffers[0]);
    r.deallocate_array<16>(buffers[1], large_buffer_bytes);
    g.deallocate<16, 16>(buffers[2]);
#endif
}

} // namespace

void run_slab_allocator_buffer_tests()
{
    test_ascending_order();
    test_slab_boundary();
    test_freed_subset();
    test_pool_keeps_one_empty_slab();
    test_pool_keeps_empty_slabs_until_arena_grows();
    test_given_back_slabs_reused();
    test_pool_shared_by_rounded_size();
    test_alignment_and_large_types();
    test_poisoning();
    test_slabs_sharing_words();
    test_nonfull_slab_bitmap_growth<single_threaded>();
    test_nonfull_slab_bitmap_growth<multi_threaded>();
    test_freed_subset_after_header_growth<single_threaded>(2200000, 300000);
    test_freed_subset_after_header_growth<multi_threaded>(2200000, 300000);
    test_slabs_of_two_pools_end_to_end();
    test_deallocation_at_boundary_inside_unit<single_threaded>();
    test_deallocation_at_boundary_inside_unit<multi_threaded>();
    test_aligned_pools_after_16_aligned_slab();
    test_buffers_of_several_slabs_reused<single_threaded>();
    test_buffers_of_several_slabs_reused<multi_threaded>();
    test_deallocation_far_below_lowest_nonfull_slab<single_threaded>();
    test_deallocation_far_below_lowest_nonfull_slab<multi_threaded>();
    test_slabs_of_one_word_and_of_4096_buffers<single_threaded>();
    test_slabs_of_one_word_and_of_4096_buffers<multi_threaded>();
    test_buffer_index_from_multiplier<slab::tunables{}>();
    test_buffer_index_from_multiplier<slab::tunables{.max_slab_bytes = 2 << 20}>();
    test_leak_sanitizer_scans_buffers();
}

} // namespace floormat
