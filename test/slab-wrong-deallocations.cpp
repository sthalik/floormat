#include "app.hpp"

#ifndef FM_NO_DEBUG3
#include "slab-allocator-tests.hpp"
#include "compat/array-size.hpp"
#include "compat/never-destroyed.hpp"
#include <cstdio>
#include <cstdlib>

namespace floormat {

using namespace floormat::slab_test;

namespace {

template<typename R>
struct wrong_deallocation
{
    const char* name;
    void(*function)(R& r);
};

template<typename R>
R& other_resource()
{
    static never_destroyed<R> r;
    return r.value;
}

struct object_destroyed_once
{
    volatile bool is_destroyed = false;

    ~object_destroyed_once() noexcept
    {
        if (is_destroyed)
            std::_Exit(0);
        is_destroyed = true;
    }
};

constexpr usize extent_bytes = 100'000, large_buffer_bytes = 40 << 20;

template<typename R>
constexpr wrong_deallocation<R> wrong_deallocations[] = {
    {"object twice", [](R& r) {
        void* const p = r.template allocate<64, 16>();
        r.template deallocate<64, 16>(p);
        r.template deallocate<64, 16>(p);
    }},
    {"object twice, the second time on another thread", [](R& r) {
        void* const p = r.template allocate<64, 16>();
        r.template deallocate<64, 16>(p);
        run_threads<1>([&](u32) { r.template deallocate<64, 16>(p); });
    }},
    {"object on two threads at once", [](R& r) {
        void* const p = r.template allocate<64, 16>();
        run_threads<2>([&](u32) { r.template deallocate<64, 16>(p); });
    }},
    {"object destroyed twice", [](R& r) {
        const slab::allocator<object_destroyed_once, R> a{&r};
        object_destroyed_once* const p = a.construct();
        a.destroy(p);
        a.destroy(p);
    }},
    {"object at offset 16", [](R& r) {
        r.template deallocate<64, 16>(static_cast<char*>(r.template allocate<64, 16>()) + 16);
    }},
    {"object at offset 1", [](R& r) {
        r.template deallocate<64, 16>(static_cast<char*>(r.template allocate<64, 16>()) + 1);
    }},
    {"buffer never handed out", [](R& r) {
        r.template deallocate<64, 16>(static_cast<char*>(r.template allocate<64, 16>()) + 64);
    }},
    {"object with another pool's size", [](R& r) {
        (void)r.template allocate<128, 16>();
        r.template deallocate<128, 16>(r.template allocate<64, 16>());
    }},
    {"object with the size of a pool that doesn't exist", [](R& r) {
        r.template deallocate<128, 16>(r.template allocate<64, 16>());
    }},
    {"object as another type of its size", [](R& r) {
        (void)r.template allocate<sizeof(same_size_a), alignof(same_size_a), same_size_a>();
        r.template deallocate<sizeof(same_size_a), alignof(same_size_a), same_size_a>(
            r.template allocate<sizeof(same_size_b), alignof(same_size_b), same_size_b>());
    }},
    {"object of another resource", [](R& r) {
        (void)r.template allocate<64, 16>();
        r.template deallocate<64, 16>(other_resource<R>().template allocate<64, 16>());
    }},
    {"object outside the arena", [](R& r) {
        alignas(64) static char object[64];
        (void)r.template allocate<64, 16>();
        r.template deallocate<64, 16>(object);
    }},
    {"object before the first allocation", [](R& r) {
        alignas(64) static char object[64];
        r.template deallocate<64, 16>(object);
    }},
    {"null object", [](R& r) {
        (void)r.template allocate<64, 16>();
        r.template deallocate<64, 16>(nullptr);
    }},
    {"array twice", [](R& r) {
        void* const p = r.template allocate_array<16>(100);
        r.template deallocate_array<16>(p, 100);
        r.template deallocate_array<16>(p, 100);
    }},
    {"64-byte aligned array twice", [](R& r) {
        void* const p = r.template allocate_array<64>(100);
        r.template deallocate_array<64>(p, 100);
        r.template deallocate_array<64>(p, 100);
    }},
    {"20000-byte array twice", [](R& r) {
        void* const p = r.template allocate_array<16>(20'000);
        r.template deallocate_array<16>(p, 20'000);
        r.template deallocate_array<16>(p, 20'000);
    }},
    {"array, then again as an object", [](R& r) {
        void* const p = r.template allocate_array<16>(64);
        r.template deallocate_array<16>(p, 64);
        r.template deallocate<64, 16>(p);
    }},
    {"array at offset 16", [](R& r) {
        r.template deallocate_array<16>(static_cast<char*>(r.template allocate_array<16>(100)) + 16, 100);
    }},
    {"array with the byte count of another size class", [](R& r) {
        (void)r.template allocate_array<16>(1000);
        r.template deallocate_array<16>(r.template allocate_array<16>(100), 1000);
    }},
    {"array with the byte count of an extent", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<16>(100), extent_bytes);
    }},
    {"array with the byte count of a large buffer", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<16>(100), large_buffer_bytes);
    }},
    {"array reallocated within its size class after its deallocation", [](R& r) {
        void* const p = r.template allocate_array<16>(100);
        r.template deallocate_array<16>(p, 100);
        (void)r.template reallocate_array<16>(p, 100, 110);
    }},
    {"array reallocated with the byte count of another size class", [](R& r) {
        (void)r.template reallocate_array<16>(r.template allocate_array<16>(100), 1000, 1010);
    }},
    {"array after its reallocation to another size class", [](R& r) {
        void* const p = r.template allocate_array<16>(100);
        (void)r.template reallocate_array<16>(p, 100, 1000);
        r.template deallocate_array<16>(p, 100);
    }},
    {"extent twice", [](R& r) {
        void* const p = r.template allocate_array<16>(extent_bytes);
        r.template deallocate_array<16>(p, extent_bytes);
        r.template deallocate_array<16>(p, extent_bytes);
    }},
    {"extent at offset 16", [](R& r) {
        r.template deallocate_array<16>(
            static_cast<char*>(r.template allocate_array<16>(extent_bytes)) + 16, extent_bytes);
    }},
    {"extent at offset 4096", [](R& r) {
        r.template deallocate_array<16>(
            static_cast<char*>(r.template allocate_array<16>(extent_bytes)) + 4096, extent_bytes);
    }},
    {"extent with a byte count one higher", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<16>(extent_bytes), extent_bytes + 1);
    }},
    {"extent with a byte count one lower", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<16>(extent_bytes), extent_bytes - 1);
    }},
    {"extent with another alignment", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<64>(extent_bytes), extent_bytes);
    }},
    {"extent as an object", [](R& r) {
        (void)r.template allocate<64, 16>();
        r.template deallocate<64, 16>(r.template allocate_array<16>(extent_bytes));
    }},
    {"large buffer twice", [](R& r) {
        void* const p = r.template allocate_array<16>(large_buffer_bytes);
        r.template deallocate_array<16>(p, large_buffer_bytes);
        r.template deallocate_array<16>(p, large_buffer_bytes);
    }},
    {"large buffer at offset 65536", [](R& r) {
        r.template deallocate_array<16>(
            static_cast<char*>(r.template allocate_array<16>(large_buffer_bytes)) + 65536, large_buffer_bytes);
    }},
    {"large buffer with a byte count one higher", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<16>(large_buffer_bytes), large_buffer_bytes + 1);
    }},
    {"large buffer of another resource", [](R& r) {
        (void)r.template allocate_array<16>(large_buffer_bytes);
        r.template deallocate_array<16>(
            other_resource<R>().template allocate_array<16>(large_buffer_bytes), large_buffer_bytes);
    }},
    {"large buffer as an object", [](R& r) {
        (void)r.template allocate<64, 16>();
        r.template deallocate<64, 16>(r.template allocate_array<16>(large_buffer_bytes));
    }},
};

template<typename R>
constexpr wrong_deallocation<R> wrong_slab_deallocations[] = {
    {"object again after its slab was given back", [](R& r) {
        void* const p = r.template allocate<64, 16>();
        r.template deallocate<64, 16>(p);
        r.release_unused_memory();
        r.template deallocate<64, 16>(p);
    }},
    {"object above every extent of the arena", [](R& r) {
        r.template deallocate<64, 16>(static_cast<char*>(r.template allocate<64, 16>()) + (16 << 20));
    }},
    {"last object of a full slab with the byte count of the extent after it", [](R& r) {
        char* last = nullptr;
        for (u32 i = 0; i < R::template pool_constants<64, 16>.num_buffers_in_first_slab; ++i)
        {
            char* const p = static_cast<char*>(r.template allocate<64, 16>());
            last = p > last ? p : last;
        }
        void* const extent = r.template allocate_array<16>(extent_bytes);
        if (extent != last + 64)
            std::_Exit(0);
        r.template deallocate_array<16>(last, extent_bytes);
    }},
    {"extent again after merging with the extent before it", [](R& r) {
        void* const p = r.template allocate_array<16>(extent_bytes);
        void* const q = r.template allocate_array<16>(extent_bytes);
        r.template deallocate_array<16>(q, extent_bytes);
        r.template deallocate_array<16>(p, extent_bytes);
        r.template deallocate_array<16>(q, extent_bytes);
    }},
};

template<typename R>
constexpr wrong_deallocation<R> wrong_deallocations_without_slabs[] = {
    {"array with another byte count of its size class", [](R& r) {
        r.template deallocate_array<16>(r.template allocate_array<16>(100), 101);
    }},
#if fm_ASAN
    // Other builds' operator new may return p again.
    {"object again after another allocation of its size", [](R& r) {
        void* const p = r.template allocate<64, 16>();
        r.template deallocate<64, 16>(p);
        (void)r.template allocate<64, 16>();
        r.template deallocate<64, 16>(p);
    }},
#endif
};

template<slab::buffer_source Source>
using resource_without_slabs =
    slab::memory_resource<void, slab::tunables{.thread_model = multi_threaded, .buffer_source = Source}>;

// Runs case i, or returns i less the number of cases.
template<typename R, usize N>
u32 deallocate_wrongly(const wrong_deallocation<R>(&cases)[N], const char* resource_name, u32 i)
{
    if (i >= N)
        return i - (u32)N;
    else
    {
        R r;
        std::printf("%s, %s\n", cases[i].name, resource_name);
        std::fflush(stdout);
        (*cases[i].function)(r);
        // r's destructor would abort too, since most of these leave a buffer allocated.
        std::_Exit(0);
    }
}

} // namespace

void Test::test_slab_wrong_deallocation(u32 i)
{
    using S = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    using M = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    using N = resource_without_slabs<slab::buffer_source::operator_new>;
    using G = resource_without_slabs<slab::buffer_source::guard_pages>;
    static_assert(4 * array_size(wrong_deallocations<S>) + 2 * array_size(wrong_slab_deallocations<S>) +
                  2 * array_size(wrong_deallocations_without_slabs<N>) == num_slab_wrong_deallocations);
    i = deallocate_wrongly(wrong_deallocations<S>, "single_threaded slabs", i);
    i = deallocate_wrongly(wrong_slab_deallocations<S>, "single_threaded slabs", i);
    i = deallocate_wrongly(wrong_deallocations<M>, "multi_threaded slabs", i);
    i = deallocate_wrongly(wrong_slab_deallocations<M>, "multi_threaded slabs", i);
    i = deallocate_wrongly(wrong_deallocations<N>, "operator_new", i);
    i = deallocate_wrongly(wrong_deallocations_without_slabs<N>, "operator_new", i);
    i = deallocate_wrongly(wrong_deallocations<G>, "guard_pages", i);
    (void)deallocate_wrongly(wrong_deallocations_without_slabs<G>, "guard_pages", i);
    std::_Exit(0);
}

} // namespace floormat
#endif
