#include "compat/slab-allocator-std.hpp"
#include "slab-allocator-tests.hpp"
#include <algorithm>
#include <utility>
#include <cr/Array.h>

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

constexpr slab::tunables with_8_kib_slabs{.arena_reservation_bytes = usize{1} << 30, .max_slab_bytes = 8192,
                                         .buffer_source = slab::buffer_source::slabs,
                                         .is_empty_slab_given_back = true};

[[fm_noinline]] void test_slab_given_back_to_pool_of_other_size()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<stamped_buffer, R> b{&r};
    constexpr auto Pa = R::pool_constants<1024, 1>, Pb = R::pool_constants<64, 8>;
    constexpr u32 n = num_buffers_in_slabs(Pa, 4), num_b = num_buffers_in_slabs(Pb, 2);
    char* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 1024, i);
    }
    for (u32 i = 0; i < num_buffers_in_slabs(Pa, 3); i++)
        a.deallocate(p[i]);
    fm_assert(a.num_committed_slabs() == 2);
    const u32 bump_offset = r.arena().bump_offset;

    Array<stamped_buffer*> q{NoInit, num_b};
    for (u32 i = 0; i < num_b; i++)
    {
        q[i] = b.construct();
        write_stamp(*q[i], i);
    }
    fm_assert(r.arena().bump_offset == bump_offset && b.num_committed_slabs() == 2);
    for (u32 i = 0; i < Pa.num_buffers_in_first_slab; i++)
    {
        p[i] = allocate_bytes(a);
        write_pattern(p[i], 1024, i);
    }
    for (u32 i = 0; i < num_b; i++)
    {
        fm_assert(read_stamp(*q[i]) == i);
        b.destroy(q[i]);
    }
    for (u32 i = 0; i < n; i++)
        if (i < Pa.num_buffers_in_first_slab || i >= num_buffers_in_slabs(Pa, 3))
        {
            fm_assert(has_pattern(p[i], 1024, i));
            a.deallocate(p[i]);
        }
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_freed_extent_merging_with_both_neighbours()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    static_assert(R::pool_constants<163840, 1>.slab_bytes == 163840);
    static_assert(R::pool_constants<229376, 1>.slab_bytes == 229376);
    R r;
    const slab::allocator<test_object<163840>, R> a{&r};
    const slab::allocator<test_object<262144>, R> b{&r};
    const slab::allocator<test_object<229376>, R> c{&r};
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
    q[262143] = 103;
    s[0] = 107;
    s[229375] = 109;
    fm_assert(q[0] == 101 && q[262143] == 103 && s[0] == 107 && s[229375] == 109);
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
[[fm_noinline]] void test_slab_index_reused_with_other_extent()
{
    using R = slab::memory_resource<void, single_threaded_without_guard_pages(IsSlabOfLastDeallocationCached)>;
    static_assert(R::template pool_constants<163840, 1>.num_buffers_per_slab == 1);
    R r;
    const slab::allocator<test_object<163840>, R> a{&r};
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
    check_buffers(live, 163840);
    for (char* q : {q1, q3, q4, p[0], p[3], p[5]})
        a.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_given_back_slab_cleared_from_small_array_caches()
{
    constexpr slab::tunables tunables = [] {
        slab::tunables t = with_8_kib_slabs;
        t.max_slab_bytes = 64 << 10;
        t.is_empty_slab_given_back = false;
        return t;
    }();
    using R = slab::memory_resource<void, tunables>;
    constexpr auto& P = R::pool_constants<512, 16>;
    constexpr u32 num_arrays = P.num_buffers_in_first_slab + P.num_buffers_per_slab;
    static_assert(P.num_buffers_per_slab > slab::detail::small_array_cache::max_cached_buffers);
    R r;
    volatile usize hidden_bytes = 512;
    const usize bytes = hidden_bytes;
    void* p[num_arrays];
    for (void*& x : p)
        x = r.allocate_array<16>(bytes);
    for (u32 i = P.num_buffers_in_first_slab; i < num_arrays; i++)
        r.deallocate_array<16>(p[i], bytes);
    const auto& s = *r.pool_state<512, 16>();
    const slab::detail::small_array_cache& cache = s.small_array_caches[s.num_small_array_caches - 1];
    fm_assert(cache.slab_of_last_deallocation == 1 && cache.slab_bytes_of_last_deallocation != 0);
    r.release_unused_memory();
    fm_assert(s.num_given_back_slabs == 1 && cache.slab_bytes_of_last_deallocation == 0);
    for (u32 i = 0; i < P.num_buffers_in_first_slab; i++)
        r.deallocate_array<16>(p[i], bytes);
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_slab_caching_stopped_by_consecutive_misses()
{
    constexpr slab::tunables tunables = [] {
        slab::tunables t = with_8_kib_slabs;
        t.is_empty_slab_given_back = false;
        return t;
    }();
    using R = slab::memory_resource<void, tunables>;
    constexpr auto& P = R::pool_constants<512, 16>;
    constexpr u32 max_misses = slab::detail::max_consecutive_slab_misses,
                  num_frees_until_caching = slab::detail::num_deallocations_between_caching_retries,
                  num_slabs = 2 * num_frees_until_caching / P.num_buffers_per_slab + 1,
                  num_buffers = P.num_buffers_in_first_slab + num_slabs * P.num_buffers_per_slab;
    R r;
    void* p[num_buffers];
    for (void*& x : p)
        x = r.allocate<512, 16>();
    volatile usize hidden_bytes = 512;
    void* arrays[slab::detail::small_array_cache::max_cached_buffers];
    for (void*& x : arrays)
        x = r.allocate_array<16>(hidden_bytes);
    // With as many arrays cached as fit, deallocate_array() frees the next one.
    for (void* x : arrays)
        r.deallocate_array<16>(x, hidden_bytes);

    const auto& s = *r.pool_state<512, 16>();
    // Consecutive values of i name buffers of different slabs.
    const auto buffer = [&](u32 i) -> void*& {
        const u32 slab = i % num_slabs, index = i / num_slabs;
        return p[P.num_buffers_in_first_slab + slab * P.num_buffers_per_slab + index];
    };
    u32 i = 0;
    for (; i < num_frees_until_caching + max_misses + 7; i++)
    {
        r.deallocate<512, 16>(buffer(i));
        fm_assert((s.slab_bytes_of_last_deallocation != 0) == (i % num_frees_until_caching < max_misses - 1));
    }

    r.deallocate_array<16>(buffer(i++), hidden_bytes);
    const slab::detail::small_array_cache& cache = s.small_array_caches[s.num_small_array_caches - 1];
    fm_assert(cache.slab_bytes_of_last_deallocation != 0 && s.slab_bytes_of_last_deallocation != 0);
    fm_assert(cache.slab_of_last_deallocation == s.slab_of_last_deallocation);

    // A free into the cached slab restarts the count.
    void*& neighbor = buffer(i - 1 + num_slabs);
    r.deallocate<512, 16>(neighbor);
    neighbor = nullptr;
    for (u32 j = 1; j <= max_misses; j++, i++)
    {
        r.deallocate<512, 16>(buffer(i));
        fm_assert((s.slab_bytes_of_last_deallocation != 0) == (j < max_misses));
    }
    for (; i < num_slabs * P.num_buffers_per_slab; i++)
        if (void* const x = buffer(i))
            r.deallocate<512, 16>(x);
    for (u32 j = 0; j < P.num_buffers_in_first_slab; j++)
        r.deallocate<512, 16>(p[j]);
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_freed_arrays_reused_last_freed_first()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    volatile usize hidden_bytes = 48;
    const usize bytes = hidden_bytes;
    // More arrays than a small_array_cache holds, so the last ones freed go to the slab.
    constexpr u32 num_cached = slab::detail::small_array_cache::max_cached_buffers,
                  num_arrays = 2 * num_cached + 3;
    char* p[num_arrays];
    for (u32 i = 0; i < num_arrays; i++)
    {
        p[i] = static_cast<char*>(r.allocate_array<16>(bytes));
        write_pattern(p[i], 48, i);
    }
    // Empties the cache, which can hold buffers taken from the slab and never allocated.
    r.release_unused_memory();
    for (u32 i = 0; i < num_arrays; i++)
    {
        fm_assert(has_pattern(p[i], 48, i));
        r.deallocate_array<16>(p[i], bytes);
#if fm_ASAN
        fm_assert(is_poisoned(p[i]) && is_poisoned(p[i] + 47));
#endif
    }
    const auto& s = *r.pool_state<48, 16>();
    fm_assert(num_allocated_buffers(s) == num_cached);
    // A size known at compile time takes the same cached arrays.
    fm_assert(r.allocate_array<16>(48) == p[num_cached - 1]);
    fm_assert(r.allocate_array<16>(bytes) == p[num_cached - 2]);
    fm_assert(num_allocated_buffers(s) == num_cached);
    fm_assert((r.num_allocated_buffers<48, 16>() == 2));
    r.deallocate_array<16>(p[num_cached - 1], bytes);
    r.deallocate_array<16>(p[num_cached - 2], 48);
    fm_assert(r.num_allocated_buffers() == 0);

    // The arrays cached above went back to the slab, whose lowest buffer comes first again.
    for (u32 i = 0; i < num_arrays; i++)
    {
        char* const q = static_cast<char*>(r.allocate_array<16>(bytes));
        fm_assert(i || q == p[0]);
        fm_assert(std::find(std::begin(p), std::end(p), q) != std::end(p));
        write_pattern(q, 48, i);
    }
    fm_assert((r.num_allocated_buffers<48, 16>() == num_arrays && r.num_committed_slabs<48, 16>() == 1));
    for (u32 i = 0; i < num_arrays; i++)
        r.deallocate_array<16>(p[i], bytes);
}

template<u32 Size>
[[fm_noinline]] void test_arrays_taken_from_lowest_free_buffers()
{
    using R = slab::memory_resource<void, with_8_kib_slabs>;
    constexpr const auto& P = R::pool_constants<Size, 16>;
    constexpr u32 num_arrays = P.num_buffers_in_first_slab + 2 * P.num_buffers_per_slab;
    constexpr u32 num_freed = (num_arrays + 2) / 3;
    constexpr u32 num_freed_in_first_slab = (P.num_buffers_in_first_slab + 2) / 3;
    constexpr u32 max_buffers_per_refill = slab::detail::small_array_cache::max_buffers_per_refill;
    constexpr bool is_full_refill = num_arrays - num_freed >= 8 * max_buffers_per_refill;
    constexpr u32 max_per_refill = is_full_refill ? max_buffers_per_refill : max_buffers_per_refill / 4;
    R r;
    volatile usize hidden_bytes = Size;
    const usize bytes = hidden_bytes;
    char* p[num_arrays];
    for (u32 i = 0; i < num_arrays; i++)
    {
        p[i] = static_cast<char*>(r.allocate_array<16>(bytes));
        write_pattern(p[i], Size, i);
        fm_assert(i == 0 || p[i] > p[i - 1]);
    }
    for (u32 i = 0; i < num_arrays; i++)
        fm_assert(has_pattern(p[i], Size, i));
    for (u32 i = 0; i < num_arrays; i += 3)
        r.deallocate_array<16>(p[i], bytes);
    r.release_unused_memory();
    const auto& s = *r.pool_state<Size, 16>();
    fm_assert(s.num_slabs_created == 3 && num_allocated_buffers(s) == num_arrays - num_freed);
    for (u32 i = 0; i < num_arrays; i += 3)
    {
        fm_assert(r.allocate_array<16>(bytes) == p[i]);
#if fm_ASAN
        fm_assert(i + 3 >= num_arrays || is_poisoned(p[i + 3]));
#endif
        // A refill leaves a slab's last free buffer.
        fm_assert(i || num_allocated_buffers(s) == num_arrays - num_freed +
                                                  std::min(max_per_refill, num_freed_in_first_slab - 1));
        write_pattern(p[i], Size, i);
    }
    fm_assert(s.num_slabs_created == 3 && num_allocated_buffers(s) == num_arrays);

    // With more than 64 buffers in the slab, its two free ones lie in different bitmap words.
    constexpr u32 last = P.num_buffers_in_first_slab - 1;
    r.deallocate_array<16>(p[0], bytes);
    r.deallocate_array<16>(p[last], bytes);
    r.release_unused_memory();
    fm_assert(r.allocate_array<16>(bytes) == p[0] && num_allocated_buffers(s) == num_arrays - 1);
    fm_assert(r.allocate_array<16>(bytes) == p[last] && num_allocated_buffers(s) == num_arrays);
    write_pattern(p[0], Size, 0);
    write_pattern(p[last], Size, last);

    for (u32 i = 0; i < num_arrays; i++)
    {
        fm_assert(has_pattern(p[i], Size, i));
        r.deallocate_array<16>(p[i], bytes);
    }
    fm_assert(r.num_allocated_buffers() == 0);
}

// 144 and 160 bytes have a small_array_cache each and share the 160-byte pool.
[[fm_noinline]] void test_arrays_cached_for_other_size_reused_before_creating_slab()
{
    using R = slab::memory_resource<void, with_8_kib_slabs>;
    constexpr u32 num_arrays = R::pool_constants<160, 16>.num_buffers_in_first_slab;
    R r;
    volatile usize hidden_bytes[] = {144, 160};
    const usize bytes_144 = hidden_bytes[0], bytes_160 = hidden_bytes[1];
    char* p[num_arrays];
    for (char*& x : p)
        x = static_cast<char*>(r.allocate_array<16>(bytes_160));
    const auto& s = *r.pool_state<160, 16>();
    fm_assert(s.num_slabs_created == 1);
    for (u32 i = 0; i < 3; i++)
        r.deallocate_array<16>(p[i * 5], bytes_160);
    fm_assert(num_allocated_buffers(s) == num_arrays);
    char* q[3];
    for (char*& x : q)
        x = static_cast<char*>(r.allocate_array<16>(bytes_144));
    fm_assert(s.num_slabs_created == 1 && num_allocated_buffers(s) == num_arrays);
    for (u32 i = 0; i < 3; i++)
    {
        fm_assert(std::find(std::begin(q), std::end(q), p[i * 5]) != std::end(q));
        r.deallocate_array<16>(p[i * 5], bytes_144);
        p[i * 5] = nullptr;
    }
    for (char* const x : p)
        if (x)
            r.deallocate_array<16>(x, bytes_160);
    fm_assert(r.num_allocated_buffers() == 0);
}

// The cached arrays of 32 sizes keep a slab each in use once every array is freed.
[[fm_noinline]] void test_full_reservation_reusing_slabs_of_cached_arrays()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 1 << 20,
                                      .max_first_slab_bytes = 32 << 10,
                                      .max_array_extent_bytes = 512 << 10,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = single_threaded, .max_slab_bytes = 32 << 10,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
    R r;
    void* p[32];
    for (u32 i = 0; i < 32; i++)
        p[i] = r.allocate_array<16>((i + 1) * 16);
    for (u32 i = 0; i < 32; i++)
        r.deallocate_array<16>(p[i], (i + 1) * 16);
    const slab::detail::arena& arena = r.arena();
    fm_assert((usize)(arena.max_bump_offset - arena.bump_offset) * 16 < 768 << 10);
    void* const q = r.allocate_array<16>(384 << 10);
    void* const s = r.allocate_array<16>(384 << 10);
    fm_assert(arena.num_allocated_array_extents == 2);
    r.deallocate_array<16>(q, 384 << 10);
    r.deallocate_array<16>(s, 384 << 10);
}

[[fm_noinline]] void test_freed_arrays_above_512_bytes_reused_last_freed_first()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    constexpr u32 num_cached = slab::detail::num_cacheable_arrays(2560), num_arrays = 2 * num_cached + 3;
    static_assert(num_cached == 6);
    R r;
    volatile usize hidden_bytes[] = {2560, 2100};
    const usize bytes = hidden_bytes[0], shorter_bytes = hidden_bytes[1];
    char* p[num_arrays];
    for (u32 i = 0; i < num_arrays; i++)
    {
        p[i] = static_cast<char*>(r.allocate_array<16>(bytes));
        write_pattern(p[i], 2560, i);
    }
    const auto& s = *r.pool_state<2560, 16>();
    for (u32 i = 0; i < num_arrays; i++)
    {
        fm_assert(has_pattern(p[i], 2560, i));
        r.deallocate_array<16>(p[i], bytes);
#if fm_ASAN
        fm_assert(is_poisoned(p[i]) && is_poisoned(p[i] + 2559));
#endif
    }
    fm_assert(s.num_cached_arrays == num_cached && num_allocated_buffers(s) == num_cached);
    // A size known at compile time and a shorter array take the same cached arrays.
    fm_assert(r.allocate_array<16>(2560) == p[num_cached - 1]);
    fm_assert(r.allocate_array<16>(shorter_bytes) == p[num_cached - 2]);
#if fm_ASAN
    fm_assert(!is_poisoned(p[num_cached - 2] + 2099) && is_poisoned(p[num_cached - 2] + 2104));
#endif
    fm_assert(num_allocated_buffers(s) == num_cached && s.num_cached_arrays == num_cached - 2);
    fm_assert((r.num_allocated_buffers<2560, 16>() == 2 && s.num_cached_arrays == 0));
    r.deallocate_array<16>(p[num_cached - 1], shorter_bytes);
    r.deallocate_array<16>(p[num_cached - 2], 2560);
    fm_assert(s.num_cached_arrays == 2);
    fm_assert(r.num_allocated_buffers() == 0);
    r.deallocate_array<16>(r.allocate_array<16>(bytes), bytes);
    char* const q = static_cast<char*>(r.allocate_array<16>(2100));
    fm_assert(num_allocated_buffers(s) == 1 && s.num_cached_arrays == 0);
#if fm_ASAN
    fm_assert(!is_poisoned(q + 2099) && is_poisoned(q + 2104));
#endif
    // The resource's destructor frees this array from the cache.
    r.deallocate_array<16>(q, 2100);
    fm_assert(s.num_cached_arrays == 1);
}

// In an arena past 512 MiB, a free that finds the pool's array cache full also frees the older half of the cache,
// unless the oldest cached array is near.
template<u32 BufferBytes>
[[fm_noinline]] void test_first_cached_arrays_freed_together()
{
    // GCC 16.2 crashes on `constexpr slab::tunables tunables{...}` when it depends on no template parameter.
    // https://gcc.gnu.org/bugzilla/show_bug.cgi?id=126811
    constexpr auto tunables = slab::tunables{.bytes_until_superpages = slab::tunables::no_superpages,
                                             .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
    constexpr auto P = R::template pool_constants<BufferBytes, 16>;
    constexpr u32 max_cached = BufferBytes <= 512 ? slab::detail::small_array_cache::max_cached_buffers
                                                  : slab::detail::num_cacheable_arrays(BufferBytes),
                  num_freed_together = max_cached / 2 + 1, num_freed = max_cached + 1 + num_freed_together,
                  num_arrays = num_buffers_in_slabs(P, 2);
    static_assert(num_freed < P.num_buffers_in_first_slab);
    R r;
    constexpr u32 large_array_bytes = 32 << 20;
    void* large_arrays[(512 << 20) / large_array_bytes + 1];

    volatile usize hidden_bytes = BufferBytes;
    const usize bytes = hidden_bytes;
    Array<char*> p{NoInit, num_arrays};
    for (u32 i = 0; i < num_arrays; i++)
    {
        if (i == P.num_buffers_in_first_slab)
            for (void*& x : large_arrays)
                x = r.template allocate_array<16>(large_array_bytes);
        p[i] = static_cast<char*>(r.template allocate_array<16>(bytes));
        write_pattern(p[i], BufferBytes, i);
    }
    fm_assert(slab::detail::has_pagemap_exceeding_l2_cache(r.arena()) && p[num_arrays - 1] - p[0] > 512 << 20);
    // Empties the cache, which can hold buffers taken from the slab and never allocated.
    r.release_unused_memory();
    const auto& s = *r.template pool_state<BufferBytes, 16>();
    fm_assert(num_allocated_buffers(s) == num_arrays && s.num_slabs_created == 2);

    u32 freed[num_freed], num_cached = 0;
    for (u32 i = 0; i < num_freed; i++)
    {
        // Two frees find the cache full, one near the oldest cached array and one in the other slab.
        const u32 k = freed[i] = i <= max_cached ? i : num_arrays - 1 - i;
        fm_assert(has_pattern(p[k], BufferBytes, k));
        r.template deallocate_array<16>(p[k], bytes);
        if (num_cached < max_cached)
            num_cached++;
        else if (i > max_cached)
            num_cached -= max_cached / 2;
        fm_assert(num_allocated_buffers(s) == num_arrays - 1 - i + num_cached);
    }
    for (u32 i = num_freed; i-- > 0; )
    {
        char* const q = static_cast<char*>(r.template allocate_array<16>(bytes));
        fm_assert(num_freed - i >= num_freed_together || q == p[freed[i]]);
        write_pattern(q, BufferBytes, num_arrays + i);
        p[freed[i]] = q;
    }
    // Arrays sharing a buffer would have overwritten each other's pattern.
    for (u32 i = 0; i < num_freed; i++)
        fm_assert(has_pattern(p[freed[i]], BufferBytes, num_arrays + i));
    fm_assert(s.num_slabs_created == 2);
    for (char* x : p)
        r.template deallocate_array<16>(x, bytes);
    for (void* x : large_arrays)
        r.template deallocate_array<16>(x, large_array_bytes);
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_object_reusing_cached_array_before_creating_slab()
{
    using R = slab::memory_resource<void, with_8_kib_slabs>;
    constexpr u32 num_arrays = R::pool_constants<1024, 16>.num_buffers_in_first_slab;
    R r;
    volatile usize hidden_bytes = 1024;
    const usize bytes = hidden_bytes;
    void* p[num_arrays];
    for (void*& x : p)
        x = r.allocate_array<16>(bytes);
    r.deallocate_array<16>(p[3], bytes);
    const auto& s = *r.pool_state<1024, 16>();
    fm_assert(num_allocated_buffers(s) == num_arrays && s.num_cached_arrays == 1);
    void* const q = r.allocate<1024, 16>();
    fm_assert(q == p[3] && s.num_slabs_created == 1 && s.num_cached_arrays == 0);
    r.deallocate<1024, 16>(q);
    for (u32 i = 0; i < num_arrays; i++)
        if (i != 3)
            r.deallocate_array<16>(p[i], bytes);
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_slabs_of_cached_arrays_given_back()
{
    constexpr slab::tunables tunables = [] {
        slab::tunables t = without_guard_pages(single_threaded);
        t.is_empty_slab_given_back = false;
        return t;
    }();
    using R = slab::memory_resource<void, tunables>;
    R r;
    static_assert(array_size_classes[16] == 640 && array_size_classes[31] == 8192);
    const auto has_num_cached_arrays_in_each_pool = [&r](u32 num) {
        return [&]<usize... I>(std::index_sequence<I...>) {
            return ((r.template pool_state<array_size_classes[16 + I], 16>()->num_cached_arrays == num) && ...);
        }(std::make_index_sequence<16>{});
    };
    for (u32 bytes : array_size_classes)
        r.deallocate_array<16>(r.allocate_array<16>(bytes), bytes);
    volatile usize hidden_bytes[] = {10240, 1024};
    const usize bytes = hidden_bytes[0], aligned_bytes = hidden_bytes[1];
    // Alignments above 16 have pools of their own, which cache nothing.
    r.deallocate_array<32>(r.allocate_array<32>(1024), 1024);
    r.deallocate_array<32>(r.allocate_array<32>(aligned_bytes), aligned_bytes);
    fm_assert((num_allocated_buffers(*r.pool_state<1024, 32>()) == 0));
    const auto& smallest = *r.pool_state<640, 16>();
    const auto& largest = *r.pool_state<8192, 16>();
    fm_assert(has_num_cached_arrays_in_each_pool(1));
    // Arrays above 8 KiB go back to their slabs at once, whether or not the compiler knows their size.
    r.deallocate_array<16>(r.allocate_array<16>(bytes), bytes);
    r.deallocate_array<16>(r.allocate_array<16>(10240), 10240);
    fm_assert((num_allocated_buffers(*r.pool_state<10240, 16>()) == 0));
    fm_assert((num_allocated_buffers(*r.pool_state<32768, 16>()) == 0));
    r.release_unused_memory();
    fm_assert(has_num_cached_arrays_in_each_pool(0));
    fm_assert(smallest.num_given_back_slabs == 1 && largest.num_given_back_slabs == 1);
}

[[fm_noinline]] void test_shorter_array_from_cache_poisoned_past_its_end()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    volatile usize hidden_bytes = 33;
    char* const p = static_cast<char*>(r.allocate_array<16>(48));
    r.deallocate_array<16>(p, 48);
    char* const q = static_cast<char*>(r.allocate_array<16>(hidden_bytes));
    fm_assert(p == q);
#if fm_ASAN
    fm_assert(!is_poisoned(q + 32) && is_poisoned(q + 33) && is_poisoned(q + 47));
#endif
    r.deallocate_array<16>(q, hidden_bytes);
}

[[fm_noinline]] void test_num_committed_slabs_after_caching_arrays()
{
    constexpr slab::tunables tunables = [] {
        slab::tunables t = with_8_kib_slabs;
        t.max_slab_bytes = 64 << 10;
        return t;
    }();
    using R = slab::memory_resource<void, tunables>;
    constexpr auto& P = R::pool_constants<512, 16>;
    constexpr u32 num_arrays = P.num_buffers_in_first_slab + P.num_buffers_per_slab + 1;
    static_assert(P.num_buffers_per_slab > slab::detail::small_array_cache::max_cached_buffers);
    R r;
    void* p[num_arrays];
    for (void*& x : p)
        x = r.allocate_array<16>(512);
    for (u32 i = P.num_buffers_in_first_slab; i < num_arrays; i++)
        r.deallocate_array<16>(p[i], 512);
    fm_assert((r.num_committed_slabs<512, 16>() == 2));
    for (u32 i = 0; i < P.num_buffers_in_first_slab; i++)
        r.deallocate_array<16>(p[i], 512);
}

[[fm_noinline]] void test_random_arrays_and_objects_sharing_pools()
{
    using R = slab::memory_resource<void, with_8_kib_slabs>;
    R r;
    struct allocation { char* p; u32 bytes; bool is_object; };
    allocation live[768] = {};
    u32 num_live = 0;
    u64 state = 12345;
    const auto next = [&state](u32 n) {
        state = state * 6364136223846793005 + 1442695040888963407;
        return (u32)((state >> 33) % n);
    };
    for (u32 i = 0; i < 400000; i++)
    {
        const u32 slot = next(768);
        allocation& a = live[slot];
        if (a.p)
        {
            fm_assert(has_pattern(a.p, a.bytes, slot));
            if (a.is_object)
                r.deallocate<48, 16>(a.p);
            else
                r.deallocate_array<16>(a.p, a.bytes);
            a.p = nullptr;
            num_live--;
        }
        else
        {
            a.is_object = next(8) == 0;
            a.bytes = a.is_object ? 48 : 1 + next(i % 100000 < 25000 ? 8192 : i % 100000 < 50000 ? 700 : 64);
            a.p = static_cast<char*>(a.is_object ? r.allocate<48, 16>() : r.allocate_array<16>(a.bytes));
            fm_assert((uintptr_t)a.p % 16 == 0);
            write_pattern(a.p, a.bytes, slot);
            num_live++;
        }
        if (next(5000) == 0)
            r.release_unused_memory();
        else if (next(5000) == 0)
            fm_assert(r.num_allocated_buffers() == num_live);
    }
    for (const allocation& a : live)
        if (a.p && a.is_object)
            r.deallocate<48, 16>(a.p);
        else if (a.p)
            r.deallocate_array<16>(a.p, a.bytes);
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_rest_below_4_kib_staying_inside_slab()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r;
    const slab::allocator<test_object<R::tunables.max_slab_bytes>, R> a{&r};
    const slab::allocator<test_object<48>, R> b{&r};
    constexpr auto Pa = R::pool_constants<R::tunables.max_slab_bytes, 1>, Pb = R::pool_constants<48, 1>;
    // b's slabs 0 and 1 leave 16 bytes of one of a's slabs, and b's slab 2 goes into the other.
    static_assert(Pa.first_slab_bytes == Pa.slab_bytes);
    static_assert(Pb.first_slab_bytes + Pb.slab_bytes == Pa.slab_bytes - 16);
    constexpr u32 num_b = num_buffers_in_slabs(Pb, 3);
    char* p[3];
    for (u32 i = 0; i < 3; i++)
        p[i] = allocate_bytes(a);
    a.deallocate(p[0]);
    a.deallocate(p[1]);

    Array<char*> q{NoInit, num_b};
    for (u32 i = 0; i < num_b; i++)
        q[i] = allocate_bytes(b);
    check_buffers(q, 48);
    // The arena took back the empty slab `a` kept.
    for (u32 i = num_b; i-- > 0; )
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

[[fm_noinline]] void test_pools_taking_back_their_given_back_slabs()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    constexpr auto Pa = R::pool_constants<48, 1>, Pb = R::pool_constants<64, 1>;
    constexpr u32 num_a = num_buffers_in_slabs(Pa, 2), num_b = num_buffers_in_slabs(Pb, 2);
    static_assert(Pa.first_slab_bytes == 65520);
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    Array<char*> p{NoInit, num_a}, q{NoInit, num_b};
    for (u32 k = 0; k < 2; k++)
    {
        for (u32 i = num_buffers_in_slabs(Pa, k); i < num_buffers_in_slabs(Pa, k + 1); i++)
            p[i] = allocate_bytes(a);
        for (u32 i = num_buffers_in_slabs(Pb, k); i < num_buffers_in_slabs(Pb, k + 1); i++)
            q[i] = allocate_bytes(b);
    }
    // a's slab 0 spans 65520 bytes, so b's slab 0 after it starts 16 bytes past its end.
    const u32 bump_offset = r.arena().bump_offset;

    for (char* x : q)
        b.deallocate(x);
    fm_assert(b.num_committed_slabs() == 1);
    for (u32 i = 0; i < num_b; i++)
        q[i] = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);

    for (char* x : p)
        a.deallocate(x);
    fm_assert(a.num_committed_slabs() == 1);
    for (u32 i = 0; i < num_a; i++)
        p[i] = allocate_bytes(a);
    fm_assert(r.arena().bump_offset == bump_offset);

    for (char* x : p)
        a.deallocate(x);
    for (char* x : q)
        b.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_64_byte_pool_slab_after_48_byte_pool_slab()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    constexpr u32 num_buffers_per_slab_of_b = 1024;
    R r;
    const slab::allocator<test_object<48>, R> a{&r};
    const slab::allocator<test_object<64>, R> b{&r};
    char* const x = allocate_bytes(a);
    write_pattern(x, 48, num_buffers_per_slab_of_b);
    Array<char*> q{NoInit, num_buffers_per_slab_of_b};
    for (u32 i = 0; i < num_buffers_per_slab_of_b; i++)
    {
        q[i] = allocate_bytes(b);
        fm_assert((uptr)q[i] % 64 == 0);
        write_pattern(q[i], 64, i);
    }
    check_buffers(q, 64);
    for (u32 i = 0; i < num_buffers_per_slab_of_b; i++)
        fm_assert(has_pattern(q[i], 64, i));
    fm_assert(has_pattern(x, 48, num_buffers_per_slab_of_b));
    for (char* y : q)
        b.deallocate(y);
    a.deallocate(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_4096_aligned_pool_taking_padding_from_free_extent()
{
    using R = slab::memory_resource<void, with_8_kib_slabs>;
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

[[fm_noinline]] void test_8192_aligned_pool_leaving_front_of_free_extent()
{
    using R = slab::memory_resource<void, with_8_kib_slabs>;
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

[[fm_noinline]] void test_free_extents_staying_in_their_resource()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    R r1, r2;
    const slab::allocator<test_object<R::tunables.max_slab_bytes>, R> a1{&r1}, a2{&r2};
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
static_assert(has_array_size_class_indexes<slab::memory_resource<void, with_8_kib_slabs>, 1>());
static_assert(has_array_size_class_indexes<slab::memory_resource<void, with_8_kib_slabs>, 16>());

[[fm_noinline]] void test_arrays_at_size_class_boundaries()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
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
[[fm_noinline]] void test_arrays_of_each_size_class_through_std_allocator()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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

template<slab::tunables Tunables, usize Align>
[[fm_noinline]] void test_arrays_reallocated()
{
    using R = slab::memory_resource<void, Tunables>;
    constexpr bool has_slabs = Tunables.buffer_source == slab::buffer_source::slabs;
    constexpr u32 sizes[] = {
        1, 16, 17, 100, 110, 112, 113, 500, 512, 513, 640, 5000, 5120, 5121, 8192, 8193, 32000, 32768,
        32769, 40'000, 100'000,
    };
    // Returns 0 for a size that comes from no pool.
    const auto pool_buffer_bytes = [](usize bytes) -> usize {
        const usize ret = bytes <= 32768 ? slab::detail::array_size_class_bytes(bytes, Align) : 0;
        return ret <= Tunables.max_slab_bytes ? ret : 0;
    };
    R r;
    u32 serial = 0;
    for (const u32 old_bytes : sizes)
        for (const u32 bytes : sizes)
        {
            char* const p = static_cast<char*>(r.template allocate_array<Align>(old_bytes));
            write_pattern(p, old_bytes, ++serial);
            char* const q = static_cast<char*>(r.template reallocate_array<Align>(p, old_bytes, bytes));
            fm_assert((uptr)q % Align == 0 && r.num_allocated_buffers() == 1);
            fm_assert(has_pattern(q, std::min(old_bytes, bytes), serial));
            const usize buffer_bytes = pool_buffer_bytes(bytes);
            if (has_slabs)
                fm_assert((q == p) == (buffer_bytes && buffer_bytes == pool_buffer_bytes(old_bytes)));
#if fm_ASAN
            fm_assert(!is_poisoned(q + bytes - 1));
            fm_assert(!has_slabs || bytes >= buffer_bytes || is_poisoned(q + bytes));
#endif
            write_pattern(q, bytes, serial);
            r.template deallocate_array<Align>(q, bytes);
            fm_assert(r.num_allocated_buffers() == 0);
        }
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_arrays_of_two_sizes_sharing_pool()
{
    using R = slab::memory_resource<void, Tunables>;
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

[[fm_noinline]] void test_freed_array_extent_merging_and_serving_slab()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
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
[[fm_noinline]] void test_freed_arrays_merging_with_free_extent_between_them(u32 first_bytes, u32 last_bytes,
    bool is_free_extent_designated_victim)
{
    // The 32-bit default maps arrays over 2 MiB outside the arena.
    constexpr slab::tunables tunables{.max_array_extent_bytes = 32 << 20,
                                      .thread_model = Model,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 free_extent_bytes = 1 << 20, longer_bytes = 1200 << 10;
    // x fits once either array merges with the free extent.
    constexpr u32 x_bytes = 1800 << 10, y_bytes = 2300 << 10;
    R r;
    const slab::detail::arena& arena = r.arena();
    slab::std_allocator<char, R> a{&r};
    char *first, *last, *next;
    if (is_free_extent_designated_victim)
    {
        char* const p = a.allocate(first_bytes + free_extent_bytes);
        last = a.allocate(last_bytes);
        next = a.allocate(longer_bytes);
        a.deallocate(p, first_bytes + free_extent_bytes);
        // The rest of p's extent becomes the designated victim.
        first = a.allocate(first_bytes);
        fm_assert(first == p);
    }
    else
    {
        first = a.allocate(first_bytes);
        char* const p = a.allocate(free_extent_bytes);
        last = a.allocate(last_bytes);
        a.deallocate(p, free_extent_bytes);
        // p's extent is too small for next, so it goes on a free list.
        next = a.allocate(longer_bytes);
    }
    const u32 bump_offset = arena.bump_offset;
    a.deallocate(first, first_bytes);
    a.deallocate(last, last_bytes);
    char* const x = a.allocate(x_bytes);
    fm_assert(arena.bump_offset == bump_offset);
    char* const y = a.allocate(y_bytes);
    write_pattern(x, x_bytes, 1);
    write_pattern(y, y_bytes, 2);
    fm_assert(has_pattern(x, x_bytes, 1) && has_pattern(y, y_bytes, 2));
    a.deallocate(x, x_bytes);
    a.deallocate(y, y_bytes);
    a.deallocate(next, longer_bytes);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_arena_counting_allocated_array_extents()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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
[[fm_noinline]] void test_array_extent_reused_after_deallocation()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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

[[fm_noinline]] void test_free_extent_of_more_than_4_mib()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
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

[[fm_noinline]] void test_2_mib_array_at_8192_alignment_from_free_extent()
{
    using R = slab::memory_resource<void,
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

template<slab::thread_model Model>
[[fm_noinline]] void test_freed_1_mib_array_extent_reused()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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

// q leaves less than a pagemap entry of p's extent, so q's extent takes the rest.
template<slab::thread_model Model>
[[fm_noinline]] void test_net_bytes_freed_counting_bytes_beside_array()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    constexpr u32 extent_bytes = 73728, bytes = extent_bytes - slab::detail::arena::bytes_per_pagemap_entry + 16;
    static_assert(bytes > slab::detail::max_array_size_class_bytes);
    R r;
    const slab::detail::arena& arena = r.arena();
    void* const p = r.template allocate_array<16>(extent_bytes);
    void* const next = r.template allocate_array<16>(extent_bytes);
    r.template deallocate_array<16>(p, extent_bytes);
    void* q = r.template allocate_array<16>(bytes);
    fm_assert(q == p);
    const u64 net_bytes_freed = arena.net_bytes_freed_since_decommitting;
    r.template deallocate_array<16>(q, bytes);
    fm_assert(arena.net_bytes_freed_since_decommitting == net_bytes_freed + extent_bytes);
    q = r.template allocate_array<16>(bytes);
    fm_assert(q == p && arena.net_bytes_freed_since_decommitting == net_bytes_freed);
    r.template deallocate_array<16>(q, bytes);
    r.template deallocate_array<16>(next, extent_bytes);
}

// An allocation past the arena's last extent, which is free but too small once aligned, reuses none of it.
template<slab::thread_model Model>
[[fm_noinline]] void test_net_bytes_freed_after_aligned_array_past_last_extent()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    constexpr u32 bytes = 40960, page = slab::detail::arena::bytes_per_pagemap_entry;
    static_assert(bytes > slab::detail::max_array_size_class_bytes);
    R r;
    const slab::detail::arena& arena = r.arena();
    void* const first = r.template allocate_array<16>(bytes);
    void* const p = r.template allocate_array<16>(bytes + page + 16);
    r.template deallocate_array<16>(p, bytes + page + 16);
    void* const q = r.template allocate_array<16>(bytes + 16);
    fm_assert(q == p);
    const u64 net_bytes_freed = arena.net_bytes_freed_since_decommitting;
    const char* const last_extent_end = arena.base + (usize)arena.bump_offset * 16;
    void* const aligned = r.template allocate_array<8192>(bytes);
    fm_assert(static_cast<char*>(aligned) > last_extent_end);
    fm_assert(net_bytes_freed == page && arena.net_bytes_freed_since_decommitting == net_bytes_freed);
    r.template deallocate_array<8192>(aligned, bytes);
    r.template deallocate_array<16>(q, bytes + 16);
    r.template deallocate_array<16>(first, bytes);
}

// Reusing an extent that a pass decommitted lazily leaves the count of bytes freed since that pass alone.
template<slab::thread_model Model>
[[fm_noinline]] void test_net_bytes_freed_after_reusing_lazily_decommitted_extent()
{
    constexpr slab::tunables tunables{.arena_reservation_bytes = 64 << 20,
                                      .max_array_extent_bytes = 8 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .decommit_policy = slab::decommit_policy::freed_byte_threshold,
                                      .freed_byte_decommit_threshold = 4 << 20,
                                      .decommit_delay_in_passes = 0,
                                      .is_free_extent_decommitted_lazily = true};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 decommitted_bytes = 5 << 20, freed_bytes = 3 << 20, reused_bytes = 9 << 19;
    R r;
    const slab::detail::arena& arena = r.arena();
    void* const p = r.template allocate_array<16>(decommitted_bytes);
    void* const next = r.template allocate_array<16>(freed_bytes);
    r.template deallocate_array<16>(p, decommitted_bytes);
    fm_assert(arena.num_automatic_decommit_passes == 1 && arena.num_extents_decommitted == 1);
    r.template deallocate_array<16>(next, freed_bytes);
    fm_assert(arena.net_bytes_freed_since_decommitting == freed_bytes);
    void* const q = r.template allocate_array<16>(reused_bytes);
    fm_assert(q == p && arena.net_bytes_freed_since_decommitting == freed_bytes);
    r.template deallocate_array<16>(q, reused_bytes);
}

// A free extent that ends where a 64 GiB arena does stays on the lists that automatic decommitting visits.
[[fm_noinline]] void test_free_extent_ending_at_end_of_arena()
{
    constexpr slab::tunables tunables{.bytes_until_superpages = slab::tunables::no_superpages,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 bytes = 32 << 20, small_bytes = 1 << 20, bytes_left = 256 << 20;
    R r;
    auto& arena = const_cast<slab::detail::arena&>(r.arena());
    slab::detail::reserve_arena_addr_range(arena);
    // The arena is smaller on 32-bit and under Valgrind.
    if ((usize)arena.max_bump_offset * 16 <= bytes_left)
        return;
    // The first array starts here. Freeing it reads the pagemap entry before its own.
    arena.bump_offset = 0u - bytes_left / 16;
    const usize page = virtual_memory::page_size();
    const usize pagemap_offset = (usize)arena.bump_offset * 16 / slab::detail::arena::bytes_per_pagemap_entry
                                 * sizeof(u32);
    arena.pagemap_memory.commit(pagemap_offset - page, page);
    char* arrays[bytes_left / bytes - 1];
    for (char*& p : arrays)
        p = static_cast<char*>(r.allocate_array<16>(bytes));
    const u32 last_bytes = (arena.max_bump_offset - arena.bump_offset) * 16;
    void* const last = r.allocate_array<16>(last_bytes);
    fm_assert(arena.bump_offset == arena.max_bump_offset);
    void* small[2];
    r.deallocate_array<16>(arrays[0], bytes);
    r.deallocate_array<16>(arrays[2], bytes);
    small[0] = r.allocate_array<16>(small_bytes);
    r.deallocate_array<16>(last, last_bytes);
    r.deallocate_array<16>(arrays[4], bytes);
    r.deallocate_array<16>(arrays[6], bytes);
    small[1] = r.allocate_array<16>(small_bytes);
    char* reused[3];
    for (u32 i = 0; i < 3; i++)
    {
        reused[i] = static_cast<char*>(r.allocate_array<16>(bytes));
        write_pattern(reused[i] + bytes - 64, 64, i + 1);
    }
    for (u32 i = 0; i < 3; i++)
    {
        fm_assert(has_pattern(reused[i] + bytes - 64, 64, i + 1));
        r.deallocate_array<16>(reused[i], bytes);
    }
    for (void* p : small)
        r.deallocate_array<16>(p, small_bytes);
    for (u32 i = 1; i < 6; i += 2)
        r.deallocate_array<16>(arrays[i], bytes);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_free_extent_ending_at_bump_offset_extended()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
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

[[fm_noinline]] void test_uncoalesced_array_extents_fitting_behind_list_head()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    // All on one uncoalesced list, and over 4096 bytes apart, so each extent fits only its own size.
    constexpr u32 sizes[] = {1005000, 1000000, 1010000};
    R r;
    slab::std_allocator<char, R> a{&r};
    char* p[std::size(sizes)];
    for (u32 i = 0; i < std::size(sizes); i++)
        p[i] = a.allocate(sizes[i]);
    for (u32 i = 0; i < std::size(sizes); i++)
        a.deallocate(p[i], sizes[i]);
    char* q[std::size(sizes)];
    q[1] = a.allocate(sizes[1]);
    q[0] = a.allocate(sizes[0]);
    q[2] = a.allocate(sizes[2]);
    fm_assert(q[0] == p[0] && q[1] == p[1] && q[2] == p[2]);
    for (u32 i = 0; i < std::size(sizes); i++)
        write_pattern(q[i], sizes[i], i + 1);
    for (u32 i = 0; i < std::size(sizes); i++)
    {
        fm_assert(has_pattern(q[i], sizes[i], i + 1));
        a.deallocate(q[i], sizes[i]);
    }
}

[[fm_noinline]] void test_uncoalesced_byte_coalesce_threshold()
{
    constexpr u32 bytes = 1 << 20;
    constexpr slab::tunables tunables{.buffer_source = slab::buffer_source::slabs,
                                     .decommit_policy = slab::decommit_policy::none,
                                     .uncoalesced_byte_coalesce_threshold = 4 * bytes};
    using R = slab::memory_resource<void, tunables>;
    R r;
    const slab::detail::arena& arena = r.arena();
    slab::std_allocator<char, R> a{&r};
    char* p[6];
    for (char*& x : p)
        x = a.allocate(bytes);
    // p[0]'s extent goes on a free list, where it can hold the half-size allocation below.
    a.deallocate(p[0], bytes);
    r.release_unused_memory();
    for (u32 i = 1; i < 4; i++)
        a.deallocate(p[i], bytes);
    char* q = a.allocate(bytes);
    fm_assert(arena.num_uncoalesced_array_extents == 2);
    a.deallocate(q, bytes);
    a.deallocate(p[4], bytes);
    q = a.allocate(bytes);
    fm_assert(arena.num_uncoalesced_array_extents == 3);
    a.deallocate(q, bytes);
    q = a.allocate(bytes / 2);
    fm_assert(arena.num_uncoalesced_array_extents == 0);
    write_pattern(q, bytes / 2, 1);
    fm_assert(has_pattern(q, bytes / 2, 1));
    a.deallocate(q, bytes / 2);
    a.deallocate(p[5], bytes);
}

template<slab::thread_model Model, bool IsEmptySlabGivenBack>
[[fm_noinline]] void test_slabs_of_pool_that_stopped_allocating_reused()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = slab::tunables{.thread_model = Model}.max_slab_bytes,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                     .is_empty_slab_given_back = IsEmptySlabGivenBack,
                                     .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 n = 20 * R::template pool_constants<64, 1>.num_buffers_per_slab;
    R r;
    const slab::allocator<test_object<64>, R> a{&r};
    const slab::allocator<test_object<128>, R> b{&r};
    Array<char*> p{NoInit, n};
    for (char*& x : p)
        x = allocate_bytes(a);
    const u32 bump_offset = r.arena().bump_offset;
    for (char* x : p)
        a.deallocate(x);
    free_cached_buffers(a);
    for (u32 i = 0; i < n / 2; i++)
        p[i] = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);
    for (u32 i = 0; i < n / 2; i++)
        b.deallocate(p[i]);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_slabs_of_pool_that_stopped_allocating_given_back()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
    constexpr auto P = R::template pool_constants<1024, 1>;
    constexpr u32 num_slabs = 4, n = num_buffers_in_slabs(P, num_slabs), slab_bytes = P.slab_bytes;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<2048>, R> b{&r};
    void* const array = r.template allocate_array<16>(slab_bytes);
    char* p[n];
    for (char*& x : p)
        x = allocate_bytes(a);
    for (char* x : p)
        a.deallocate(x);
    free_cached_buffers(a);
    r.template deallocate_array<16>(array, slab_bytes);
    const auto& s = *r.template pool_state<1024, 1, test_object<1024>>();
    fm_assert(s.num_slabs_created == num_slabs);
    // The frees gave back every empty slab but the one the pool keeps.
    fm_assert(s.num_given_back_slabs == num_slabs - 1);
    const u32 bump_offset = r.arena().bump_offset;
    char* const q = allocate_bytes(b);
    fm_assert(r.arena().bump_offset == bump_offset);
    b.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model, bool IsEmptySlabGivenBack>
[[fm_noinline]] void test_one_array_per_size_class_reusing_one_slab()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                     .is_empty_slab_given_back = IsEmptySlabGivenBack,
                                     .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, tunables>;
    R r;
    u32 last_index = (u32)-1, num_size_classes = 0;
    for (u32 bytes = 16; bytes <= slab::detail::max_array_size_class_bytes; bytes += 16)
        if (const u32 index = R::template array_size_class_index<16>(bytes); index != last_index)
        {
            last_index = index;
            num_size_classes++;
            void* const p = r.template allocate_array<16>(bytes);
            r.template deallocate_array<16>(p, bytes);
            free_cached_buffers(r);
        }
    fm_assert(num_size_classes > 16 && (usize)r.arena().bump_offset * 16 <= 2 * tunables.max_slab_bytes);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_emptied_slabs_reused_by_arrays()
{
    constexpr slab::tunables tunables{.max_first_slab_bytes = 64 << 10,
                                     .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                     .is_empty_slab_given_back = false,
                                     .emptied_slab_byte_reclaim_threshold = 0};
    using R = slab::memory_resource<void, tunables>;
    constexpr auto P = R::template pool_constants<1024, 1>;
    constexpr u32 num_slabs = 24, n = num_buffers_in_slabs(P, num_slabs), slab_bytes = P.slab_bytes;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<2048>, R> b{&r};
    Array<char*> p{NoInit, n};
    for (char*& x : p)
        x = allocate_bytes(a);
    char* const q = allocate_bytes(b);
    auto empty_slab = [&](u32 k) {
        for (u32 i = num_buffers_in_slabs(P, k); i < num_buffers_in_slabs(P, k + 1); i++)
            a.deallocate(p[i]);
        free_cached_buffers(a);
    };
    empty_slab(5);
    empty_slab(17);
    fm_assert(a.num_committed_slabs() == num_slabs);
    const u32 bump_offset = r.arena().bump_offset;
    void* arrays[3];
    arrays[0] = r.template allocate_array<16>(slab_bytes);
    arrays[1] = r.template allocate_array<16>(slab_bytes);
    fm_assert(a.num_committed_slabs() == num_slabs - 2 && r.arena().bump_offset == bump_offset);
    fm_assert(r.arena().first_pool_needing_empty_slab_check == (u32)-1);
    empty_slab(9);
    arrays[2] = r.template allocate_array<16>(slab_bytes);
    fm_assert(a.num_committed_slabs() == num_slabs - 3 && r.arena().bump_offset == bump_offset);
    fm_assert(r.arena().first_pool_needing_empty_slab_check == (u32)-1);
    for (void* x : arrays)
        r.template deallocate_array<16>(x, slab_bytes);
    for (u32 k = 0; k < num_slabs; k++)
        if (k != 5 && k != 9 && k != 17)
            empty_slab(k);
    b.deallocate(q);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

template<slab::thread_model Model>
[[fm_noinline]] void test_emptied_slab_byte_reclaim_threshold()
{
    constexpr u32 slab_bytes = 65536;
    constexpr slab::tunables tunables{.max_first_slab_bytes = slab_bytes,
                                      .thread_model = Model, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true,
                                      .emptied_slab_byte_reclaim_threshold = 2 * slab_bytes};
    using R = slab::memory_resource<void, tunables>;
    R r;
    const slab::allocator<test_object<1024>, R> a{&r};
    const slab::allocator<test_object<2048>, R> b{&r};
    const slab::allocator<test_object<4096>, R> c{&r};
    const slab::allocator<test_object<8192>, R> d{&r};
    a.deallocate(allocate_bytes(a));
    free_cached_buffers(a);
    b.deallocate(allocate_bytes(b));
    free_cached_buffers(b);
    fm_assert(r.arena().emptied_slab_bytes == 2 * slab_bytes);
    const u32 bump_offset_before_c = r.arena().bump_offset;
    char* const p = allocate_bytes(c);
    fm_assert(r.arena().bump_offset > bump_offset_before_c);
    fm_assert(a.num_committed_slabs() == 1 && b.num_committed_slabs() == 1);
    c.deallocate(p);
    free_cached_buffers(c);
    fm_assert(r.arena().emptied_slab_bytes == 3 * slab_bytes);
    const u32 bump_offset_before_d = r.arena().bump_offset;
    char* const q = allocate_bytes(d);
    fm_assert(r.arena().bump_offset == bump_offset_before_d && r.arena().emptied_slab_bytes == 0);
    fm_assert(a.num_committed_slabs() == 0 && b.num_committed_slabs() == 0 && c.num_committed_slabs() == 0);
    d.deallocate(q);
    free_cached_buffers(d);
    fm_assert(r.arena().emptied_slab_bytes == slab_bytes);
}

[[fm_noinline]] void test_kept_slab_emptied_again_after_reclaiming()
{
    constexpr u32 slab_bytes = 65536;
    constexpr slab::tunables tunables{.max_first_slab_bytes = slab_bytes,
                                      .thread_model = slab::thread_model::single_threaded,
                                      .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true,
                                      .emptied_slab_byte_reclaim_threshold = slab_bytes};
    using R = slab::memory_resource<void, tunables>;
    R r;
    r.deallocate_array<16>(r.allocate_array<16>(1024), 1024);
    free_cached_buffers(r);
    void* const p = r.allocate_array<16>(1024);
    r.deallocate_array<16>(r.allocate_array<16>(2048), 2048);
    free_cached_buffers(r);
    fm_assert(r.arena().emptied_slab_bytes == 2 * slab_bytes);
    const u32 bump_offset_before_q = r.arena().bump_offset;
    void* const q = r.allocate_array<16>(4096);
    fm_assert(r.arena().bump_offset == bump_offset_before_q && r.arena().emptied_slab_bytes == 0);
    // give_back_empty_slabs() cleared the emptied bit of p's slab while p lived, so this free sets it again.
    r.deallocate_array<16>(p, 1024);
    free_cached_buffers(r);
    fm_assert(r.arena().emptied_slab_bytes == slab_bytes);
    r.deallocate_array<16>(q, 4096);
}

template<u32 MaxSlabBytes, slab::thread_model Model, usize Align>
[[fm_noinline]] void test_array_size_classes_with_slab_limit()
{
    constexpr slab::tunables tunables{.thread_model = Model, .max_slab_bytes = MaxSlabBytes,
                                      .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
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

} // namespace

void run_slab_allocator_extent_tests()
{
    test_slab_given_back_to_pool_of_other_size();
    test_freed_extent_merging_with_both_neighbours();
    test_slab_index_reused_with_other_extent<true>();
    test_slab_index_reused_with_other_extent<false>();
    test_given_back_slab_cleared_from_small_array_caches();
    test_slab_caching_stopped_by_consecutive_misses();
    test_freed_arrays_reused_last_freed_first();
    test_arrays_taken_from_lowest_free_buffers<16>();
    test_arrays_taken_from_lowest_free_buffers<48>();
    test_arrays_taken_from_lowest_free_buffers<128>();
    test_arrays_taken_from_lowest_free_buffers<256>();
    test_arrays_cached_for_other_size_reused_before_creating_slab();
    test_full_reservation_reusing_slabs_of_cached_arrays();
    test_freed_arrays_above_512_bytes_reused_last_freed_first();
    if constexpr (sizeof(void*) == 8)
    {
        test_first_cached_arrays_freed_together<48>();
        test_first_cached_arrays_freed_together<2560>();
    }
    test_object_reusing_cached_array_before_creating_slab();
    test_slabs_of_cached_arrays_given_back();
    test_shorter_array_from_cache_poisoned_past_its_end();
    test_num_committed_slabs_after_caching_arrays();
    test_random_arrays_and_objects_sharing_pools();
    test_rest_below_4_kib_staying_inside_slab();
    test_pools_taking_back_their_given_back_slabs();
    test_64_byte_pool_slab_after_48_byte_pool_slab();
    test_4096_aligned_pool_taking_padding_from_free_extent();
    test_8192_aligned_pool_leaving_front_of_free_extent();
    test_free_extents_staying_in_their_resource();
    test_array_size_classes_with_slab_limit<8192, single_threaded, 16>();
    test_array_size_classes_with_slab_limit<9000, multi_threaded, 16>();
    test_array_size_classes_with_slab_limit<65536, multi_threaded, 8192>();
    test_arrays_at_size_class_boundaries();
    test_arrays_of_each_size_class_through_std_allocator<single_threaded>();
    test_arrays_of_each_size_class_through_std_allocator<multi_threaded>();
    test_arrays_of_two_sizes_sharing_pool<without_guard_pages(single_threaded)>();
    test_arrays_of_two_sizes_sharing_pool<slab::tunables{.buffer_source = slab::buffer_source::guard_pages}>();
    test_arrays_of_two_sizes_sharing_pool<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_arrays_reallocated<without_guard_pages(single_threaded), 16>();
    test_arrays_reallocated<without_guard_pages(single_threaded), 256>();
    test_arrays_reallocated<without_guard_pages(multi_threaded), 16>();
    test_arrays_reallocated<with_arrays_mapped_above_largest_slab, 16>();
    test_arrays_reallocated<with_8_kib_slabs, 16>();
    test_arrays_reallocated<slab::tunables{.buffer_source = slab::buffer_source::guard_pages}, 16>();
    test_arrays_reallocated<slab::tunables{.buffer_source = slab::buffer_source::operator_new}, 16>();
    test_freed_array_extent_merging_and_serving_slab();
    test_freed_arrays_merging_with_free_extent_between_them<single_threaded>(1536 << 10, 1024 << 10, false);
    test_freed_arrays_merging_with_free_extent_between_them<single_threaded>(1024 << 10, 1536 << 10, false);
    test_freed_arrays_merging_with_free_extent_between_them<single_threaded>(1536 << 10, 1024 << 10, true);
    test_freed_arrays_merging_with_free_extent_between_them<single_threaded>(1024 << 10, 1536 << 10, true);
    test_freed_arrays_merging_with_free_extent_between_them<multi_threaded>(1536 << 10, 1024 << 10, false);
    test_freed_arrays_merging_with_free_extent_between_them<multi_threaded>(1024 << 10, 1536 << 10, false);
    test_freed_arrays_merging_with_free_extent_between_them<multi_threaded>(1536 << 10, 1024 << 10, true);
    test_freed_arrays_merging_with_free_extent_between_them<multi_threaded>(1024 << 10, 1536 << 10, true);
    test_arena_counting_allocated_array_extents<single_threaded>();
    test_arena_counting_allocated_array_extents<multi_threaded>();
    test_array_extent_reused_after_deallocation<multi_threaded>();
    test_free_extent_of_more_than_4_mib();
    test_2_mib_array_at_8192_alignment_from_free_extent();
    test_freed_1_mib_array_extent_reused<single_threaded>();
    test_freed_1_mib_array_extent_reused<multi_threaded>();
    test_net_bytes_freed_counting_bytes_beside_array<single_threaded>();
    test_net_bytes_freed_counting_bytes_beside_array<multi_threaded>();
    test_net_bytes_freed_after_aligned_array_past_last_extent<single_threaded>();
    test_net_bytes_freed_after_aligned_array_past_last_extent<multi_threaded>();
    test_net_bytes_freed_after_reusing_lazily_decommitted_extent<single_threaded>();
    test_net_bytes_freed_after_reusing_lazily_decommitted_extent<multi_threaded>();
    test_free_extent_ending_at_end_of_arena();
    test_free_extent_ending_at_bump_offset_extended<single_threaded>();
    test_free_extent_ending_at_bump_offset_extended<multi_threaded>();
    test_uncoalesced_array_extents_fitting_behind_list_head();
    test_uncoalesced_byte_coalesce_threshold();
    test_slabs_of_pool_that_stopped_allocating_reused<single_threaded, false>();
    test_slabs_of_pool_that_stopped_allocating_reused<single_threaded, true>();
    test_slabs_of_pool_that_stopped_allocating_reused<multi_threaded, false>();
    test_slabs_of_pool_that_stopped_allocating_reused<multi_threaded, true>();
    test_slabs_of_pool_that_stopped_allocating_given_back<multi_threaded>();
    test_one_array_per_size_class_reusing_one_slab<single_threaded, false>();
    test_one_array_per_size_class_reusing_one_slab<single_threaded, true>();
    test_one_array_per_size_class_reusing_one_slab<multi_threaded, false>();
    test_one_array_per_size_class_reusing_one_slab<multi_threaded, true>();
    test_emptied_slabs_reused_by_arrays<single_threaded>();
    test_emptied_slabs_reused_by_arrays<multi_threaded>();
    test_emptied_slab_byte_reclaim_threshold<single_threaded>();
    test_emptied_slab_byte_reclaim_threshold<multi_threaded>();
    test_kept_slab_emptied_again_after_reclaiming();
}

} // namespace floormat
