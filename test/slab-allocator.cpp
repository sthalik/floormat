#include "app.hpp"
#include "slab-allocator-tests.hpp"

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

struct tag_array_extent_freed_twice;
struct tag_buffer_freed_twice;
struct tag_buffer_freed_again_after_merge;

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
    run_slab_allocator_buffer_tests();
    run_slab_allocator_object_tests();
    run_slab_allocator_virtual_memory_tests();
    run_slab_allocator_extent_tests();
    test_slab_global_std_allocator();
}

} // namespace floormat
