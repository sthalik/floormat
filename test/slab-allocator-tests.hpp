#pragma once
#include "slab-allocator-common.hpp"
#include "compat/slab-allocator.inl"
#include <memory_resource>

namespace floormat::slab_test {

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

using default_resource = slab::memory_resource<void>;
static_assert(default_resource::size_class_index(1, 1) == default_resource::size_class_index(16, 16));
static_assert(default_resource::size_class_index(32, 32) != default_resource::size_class_index(32, 16));
static_assert(default_resource::size_class_index(default_resource::tunables.max_slab_bytes, 8192) <
              default_resource::num_size_classes);
static_assert(default_resource::size_class_index(default_resource::tunables.max_slab_bytes + 1, 16) == (u32)-1);
static_assert(default_resource::size_class_index((usize)-1, 32) == (u32)-1);
static_assert(default_resource::size_class_index((usize)-31, 32) == (u32)-1);
static_assert(can_allocate<default_resource, 16, 8192> && !can_allocate<default_resource, 16, 16384>);
static_assert(!can_allocate<default_resource, 16, 0> && !can_allocate<default_resource, 16, 3>);
static_assert(can_allocate_array<default_resource, 8192> && !can_allocate_array<default_resource, 16384>);
static_assert(!can_allocate_array<default_resource, 0> && !can_allocate_array<default_resource, 3>);
static_assert(!std::is_base_of_v<std::pmr::memory_resource, default_resource>);

struct same_size_a { u64 x[6]; };
struct same_size_b { u64 y[6]; };
struct alignas(4096) object_aligned_4096 { char bytes[4096]; };
struct alignas(8192) aligned_8_kib_object { char bytes[8192]; };

constexpr slab::tunables with_arrays_mapped_above_largest_slab = [] {
    slab::tunables tunables = without_guard_pages(single_threaded);
    tunables.max_array_extent_bytes = tunables.max_slab_bytes;
    return tunables;
}();

constexpr u32 array_size_classes[] = {
    16, 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 640, 768, 896, 1024,
    1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192,
    10240, 12288, 14336, 16384, 20480, 24576, 28672, 32768,
};

} // namespace floormat::slab_test

namespace floormat {

// Every test these call is [[fm_noinline]]. With ASan, the memory_resource objects of inlined tests
// don't share stack space and would overflow the 1 MiB stack.
void run_slab_allocator_buffer_tests();
void run_slab_allocator_object_tests();
void run_slab_allocator_virtual_memory_tests();
void run_slab_allocator_extent_tests();

} // namespace floormat
