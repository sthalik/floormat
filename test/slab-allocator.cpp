#include "app.hpp"
#include "slab-allocator-tests.hpp"
#include "compat/never-destroyed.hpp"

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

template<slab::thread_model Model>
void test_array_extent_freed_twice()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    void* const p = r.template allocate_array<16>(65536);
    r.template deallocate_array<16>(p, 65536);
    r.template deallocate_array<16>(p, 65536);
}

template<slab::thread_model Model>
void test_buffer_freed_twice()
{
    using R = slab::memory_resource<void, without_guard_pages(Model)>;
    R r;
    void* const p = r.template allocate<16, 16>();
    [[maybe_unused]] void* const q = r.template allocate<16, 16>();
    r.template deallocate<16, 16>(p);
    r.template deallocate<16, 16>(p);
}

void test_cached_array_freed_twice()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    static never_destroyed<R> resource;
    R& r = resource.value;
    void* const p = r.allocate_array<16>(48);
    void* const q = r.allocate_array<16>(48);
    r.deallocate_array<16>(q, 48);
    r.deallocate_array<16>(p, 48);
    r.deallocate_array<16>(p, 48);
    free_cached_buffers(r);
}

void deallocate_wrongly_with_cached_arrays(u32 i)
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    static never_destroyed<R> resource;
    R& r = resource.value;
    char* p[11];
    for (char*& x : p)
        x = static_cast<char*>(r.allocate_array<16>(48));
    const auto deallocate_first = [&](u32 n) {
        for (u32 j = 0; j < n; j++)
            r.deallocate_array<16>(p[j], 48);
    };
    switch (i)
    {
    case 0: // an array that went back to its slab
        deallocate_first(9);
        r.deallocate_array<16>(p[8], 48);
        break;
    case 1: // a cached array that was not the last one freed
        deallocate_first(3);
        r.deallocate_array<16>(p[0], 48);
        break;
    case 2: // not the start of an array
        deallocate_first(3);
        r.deallocate_array<16>(p[10] + 16, 48);
        break;
    case 3: // another pool's size
        r.deallocate_array<16>(r.allocate_array<16>(64), 64);
        r.deallocate_array<16>(p[10], 64);
        break;
    default:
        break;
    }
    free_cached_buffers(r);
}

template<u32 Size>
void test_buffer_freed_again_after_merge()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    // Each size takes its own NumWords instantiation of free_first_buffers_of_thread_cache_bin().
    static_assert(R::template pool_constants<16, 16>.num_bitmap_words_per_slab > 1);
    static_assert(R::template pool_constants<1024, 16>.num_bitmap_words_per_slab == 1);
    R r;
    void* const p = r.template allocate<Size, 16>();
    [[maybe_unused]] void* const q = r.template allocate<Size, 16>();
    r.template deallocate<Size, 16>(p);
    fm_assert((r.template num_allocated_buffers<Size, 16>() == 1));
    r.template deallocate<Size, 16>(p);
    free_cached_buffers(r);
}

// Frees the 32-byte pool's buffer at the arena's start through the 16-byte pool, whose slab 0 was given back.
void test_buffer_freed_into_given_back_slab()
{
    constexpr slab::tunables tunables{.max_slab_bytes = 8192, .max_first_slab_bytes = 8192,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs,
                                      .is_empty_slab_given_back = true};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 num_buffers_per_slab = R::pool_constants<16, 16>.num_buffers_per_slab;
    static_assert(R::pool_constants<16, 16>.num_buffers_in_first_slab == num_buffers_per_slab);
    // Never destroyed, since destroy_pool() aborts on the 32-byte pool's buffer when deallocate() misses the
    // wrong free. Static, so LeakSanitizer finds it reachable.
    static never_destroyed<R> resource;
    R& r = resource.value;
    void* const p = r.allocate<32, 16>();
    void* buffers[2 * num_buffers_per_slab];
    for (void*& buffer : buffers)
        buffer = r.allocate<16, 16>();
    // Slab 1 empties first, so the pool keeps it and gives back slab 0.
    for (u32 i = num_buffers_per_slab; i < 2 * num_buffers_per_slab; i++)
        r.deallocate<16, 16>(buffers[i]);
    for (u32 i = 0; i < num_buffers_per_slab; i++)
        r.deallocate<16, 16>(buffers[i]);
    free_cached_buffers(r);
    r.deallocate<16, 16>(p);
    free_cached_buffers(r);
}

// Frees the start of the arena's reservation as a large buffer while another large buffer is live.
void test_large_buffer_freed_inside_arena()
{
    constexpr slab::tunables tunables{.max_array_extent_bytes = 1 << 20,
                                      .bytes_until_superpages = slab::tunables::no_superpages,
                                      .thread_model = multi_threaded, .buffer_source = slab::buffer_source::slabs};
    using R = slab::memory_resource<void, tunables>;
    constexpr u32 bytes = 2 << 20;
    // Never destroyed, since its destructor would touch the reservation that the wrong free released.
    static never_destroyed<R> resource;
    R& r = resource.value;
    [[maybe_unused]] void* const large_buffer = r.allocate_array<16>(bytes);
    [[maybe_unused]] void* const array = r.allocate_array<16>(65536);
    r.deallocate_array<16>(r.arena().memory.data(), bytes);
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

void Test::test_slab_cached_array_freed_twice()
{
    test_cached_array_freed_twice();
}

void Test::test_slab_wrong_deallocation_with_cached_arrays(u32 i)
{
    deallocate_wrongly_with_cached_arrays(i);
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

void Test::test_slab_buffer_freed_into_given_back_slab()
{
    test_buffer_freed_into_given_back_slab();
}

void Test::test_slab_large_buffer_freed_inside_arena()
{
    test_large_buffer_freed_inside_arena();
}

void Test::test_slab_allocator()
{
    run_slab_allocator_buffer_tests();
    run_slab_allocator_object_tests();
    run_slab_allocator_virtual_memory_tests();
    run_slab_allocator_extent_tests();
    test_slab_global_std_allocator();
}

} // namespace floormat
