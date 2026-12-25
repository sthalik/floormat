#pragma once
#include "compat/slab-allocator.hpp"
#include "compat/enumerate.hpp"
#include "compat/latch.hpp"
#include "compat/stl/thread.hpp"
#include <array>
#include <source_location>

namespace floormat::slab_test {

template<usize Size> struct test_object { char bytes[Size]; };
template<usize N> struct u32_array { u32 values[N]; };
struct stamped_buffer { u64 words[8]; };
struct stamped_12_byte_buffer { u32 words[3]; };

#if fm_ASAN
bool is_poisoned(const void* p);
bool is_owned_by_asan_allocator(const void* p);
#endif
void write_stamp(stamped_buffer& b, u32 serial);
u32 read_stamp(const stamped_buffer& b);
void write_stamp(stamped_12_byte_buffer& b, u32 serial);
u32 read_stamp(const stamped_12_byte_buffer& b);
void write_pattern(char* p, u32 bytes, u32 serial);
bool has_pattern(const char* p, u32 bytes, u32 serial);
void check_buffers(ArrayView<char* const> buffers, u32 bytes,
                   std::source_location location = std::source_location::current());
void shuffle(ArrayView<u32> values, u64 seed);
void test_slab_global_std_allocator();

constexpr slab::tunables without_guard_pages(slab::thread_model thread_model)
{
    return {.max_first_slab_bytes = 64 << 10,
            .thread_model = thread_model, .buffer_source = slab::buffer_source::slabs,
            .is_empty_slab_given_back = true};
}

constexpr slab::tunables with_pool_per_type(slab::thread_model thread_model,
                                           slab::buffer_source buffer_source = slab::buffer_source::slabs)
{
    return {.max_first_slab_bytes = 64 << 10,
            .thread_model = thread_model, .buffer_source = buffer_source, .has_pool_per_type = true,
            .is_empty_slab_given_back = true};
}

constexpr slab::tunables without_pool_per_type(slab::thread_model thread_model,
                                              slab::buffer_source buffer_source = slab::buffer_source::slabs)
{
    return {.max_first_slab_bytes = 64 << 10,
            .thread_model = thread_model, .buffer_source = buffer_source, .has_pool_per_type = false,
            .is_empty_slab_given_back = true};
}

// Returns how many buffers a pool's first num_slabs slabs hold.
// That is also the index of the first buffer in the slab after them.
constexpr u32 num_buffers_in_slabs(const slab::detail::pool_constants& P, u32 num_slabs)
{
    return num_slabs == 0 ? 0 : P.num_buffers_in_first_slab + (num_slabs - 1) * P.num_buffers_per_slab;
}

template<typename T, typename R>
char* allocate_bytes(const slab::allocator<T, R>& a)
{
    return static_cast<char*>(a.allocate());
}

// Frees the calling thread's cached buffers of an allocator's pool, or of every pool of a resource.
// A slab holding a cached buffer can't empty.
template<typename T>
void free_cached_buffers(T& allocator_or_resource)
{
    (void)allocator_or_resource.num_allocated_buffers();
}

template<u32 N, typename F>
void run_threads(F&& fn)
{
    Latch start_gun(N);
    std::array<std::thread, N> threads;
    for (auto& [i, t] : enumerate(threads))
        t = std::thread([&, i] {
            start_gun.arrive_and_wait();
            fn(i);
        });
    for (u32 i = 0; i < N; ++i)
        threads[i].join();
}

} // namespace floormat::slab_test
