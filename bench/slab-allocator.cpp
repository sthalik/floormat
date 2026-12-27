#include "compat/slab-allocator.inl"
#include "compat/slab-allocator-std.hpp"
#include "compat/atomic.hpp"
#include "compat/nanosecond.hpp"
#include "compat/start-lifetime-as.hpp"
#include "compat/timer.hpp"
#include "compat/virtual-memory.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <new>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <cr/Array.h>
#include <benchmark/benchmark.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#elifdef __linux__
#include <cstdio>
#include <sys/mman.h>
#endif

namespace floormat {

namespace {

struct allocated_object { u64 words[8]; };
static_assert(sizeof(allocated_object) == 64);

constexpr usize object_bytes = sizeof(allocated_object), object_align = alignof(allocated_object);

struct larger_object { u64 words[24]; };

constexpr usize larger_object_bytes = sizeof(larger_object), larger_object_align = alignof(larger_object);

struct new_delete_resource
{
    static constexpr usize max_alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
    template<usize Align> static constexpr usize min_buffer_alignment = Align;

    template<usize Size, usize Align, typename T = void> void* allocate();
    template<usize Size, usize Align, typename T = void> void deallocate(void* p) noexcept;
    template<usize Align> void* allocate_array(usize bytes);
    template<usize Align> void deallocate_array(void* p, usize bytes) noexcept;
};

template<usize Size, usize Align, typename T>
void* new_delete_resource::allocate()
{
    return ::operator new(Size);
}

template<usize Size, usize Align, typename T>
void new_delete_resource::deallocate(void* p) noexcept
{
#ifdef __cpp_sized_deallocation
    ::operator delete(p, Size);
#else
    ::operator delete(p);
#endif
}

template<usize Align>
void* new_delete_resource::allocate_array(usize bytes)
{
    return ::operator new(bytes);
}

template<usize Align>
void new_delete_resource::deallocate_array(void* p, usize bytes) noexcept
{
#ifdef __cpp_sized_deallocation
    ::operator delete(p, bytes);
#else
    (void)bytes;
    ::operator delete(p);
#endif
}

constexpr slab::tunables without_guard_pages(slab::thread_model thread_model)
{
    return {.thread_model = thread_model, .buffer_source = slab::buffer_source::slabs};
}

template<slab::thread_model ThreadModel>
using slab_resource = slab::memory_resource<void, without_guard_pages(ThreadModel)>;
template<slab::thread_model ThreadModel>
using slab_resource_without_superpages = slab::memory_resource<void, slab::tunables{
    .bytes_until_superpages = slab::tunables::no_superpages, .thread_model = ThreadModel,
    .buffer_source = slab::buffer_source::slabs}>;

constexpr slab::tunables with_arrays_mapped_above_largest_slab(slab::thread_model thread_model)
{
    slab::tunables tunables = without_guard_pages(thread_model);
    tunables.max_array_extent_bytes = tunables.max_slab_bytes;
    return tunables;
}

template<slab::thread_model ThreadModel>
using slab_resource_with_arrays_mapped_above_largest_slab =
    slab::memory_resource<void, with_arrays_mapped_above_largest_slab(ThreadModel)>;

constexpr slab::tunables without_pool_per_type(slab::thread_model thread_model)
{
    slab::tunables tunables = without_guard_pages(thread_model);
    tunables.has_pool_per_type = false;
    return tunables;
}

template<slab::thread_model ThreadModel>
using slab_resource_without_pool_per_type = slab::memory_resource<void, without_pool_per_type(ThreadModel)>;

constexpr slab::tunables with_2_mib_slabs = {.max_first_slab_bytes = 2 << 20, .max_slab_bytes = 2 << 20,
                                             .buffer_source = slab::buffer_source::slabs};
using slab_resource_with_2_mib_slabs = slab::memory_resource<void, with_2_mib_slabs>;

constexpr slab::tunables with_superpages_from_arena_base(slab::thread_model thread_model)
{
    return {.bytes_until_superpages = 0, .thread_model = thread_model, .buffer_source = slab::buffer_source::slabs};
}

template<slab::thread_model ThreadModel>
using slab_resource_with_superpages_from_arena_base =
    slab::memory_resource<void, with_superpages_from_arena_base(ThreadModel)>;

constexpr slab::tunables without_automatic_decommitting(slab::thread_model thread_model)
{
    slab::tunables tunables = without_guard_pages(thread_model);
    tunables.decommit_policy = slab::decommit_policy::none;
    return tunables;
}

template<slab::thread_model ThreadModel>
using slab_resource_without_automatic_decommitting =
    slab::memory_resource<void, without_automatic_decommitting(ThreadModel)>;

constexpr slab::tunables with_freed_byte_decommit_threshold(usize freed_byte_decommit_threshold)
{
    slab::tunables tunables = without_guard_pages(slab::thread_model::single_threaded);
    tunables.freed_byte_decommit_threshold = freed_byte_decommit_threshold;
    return tunables;
}

consteval slab::tunables with_committed_free_byte_watermarks(double high_watermark_fraction)
{
    slab::tunables tunables = without_guard_pages(slab::thread_model::single_threaded);
    tunables.decommit_policy = slab::decommit_policy::committed_free_byte_watermarks;
    tunables.committed_free_byte_high_watermark_fraction = high_watermark_fraction;
    tunables.committed_free_byte_low_watermark_fraction = high_watermark_fraction / 2;
    return tunables;
}

constexpr slab::tunables with_decommit_delay_in_passes(slab::tunables tunables, u8 decommit_delay_in_passes)
{
    tunables.decommit_delay_in_passes = decommit_delay_in_passes;
    return tunables;
}

constexpr slab::tunables with_decommit_policy(slab::tunables tunables, slab::decommit_policy decommit_policy)
{
    tunables.decommit_policy = decommit_policy;
    return tunables;
}

constexpr slab::tunables with_free_extent_decommitted_lazily(slab::tunables tunables,
                                                             bool is_free_extent_decommitted_lazily)
{
    tunables.is_free_extent_decommitted_lazily = is_free_extent_decommitted_lazily;
    return tunables;
}

constexpr slab::tunables with_free_superpages_kept_committed(slab::thread_model thread_model)
{
    slab::tunables tunables = without_guard_pages(thread_model);
    tunables.is_free_superpage_kept_committed = true;
    return tunables;
}

template<slab::thread_model ThreadModel>
using slab_resource_with_free_superpages_kept_committed =
    slab::memory_resource<void, with_free_superpages_kept_committed(ThreadModel)>;

#ifdef _WIN32
template<typename T>
double share_on_superpages(const Array<T*>& objects)
{
    Array<PSAPI_WORKING_SET_EX_INFORMATION> info{ValueInit, objects.size()};
    for (u32 i = 0; i < objects.size(); i++)
        info[i].VirtualAddress = objects[i];
    fm_assert(QueryWorkingSetEx(GetCurrentProcess(), info.data(), DWORD(sizeof(info[0]) * info.size())));
    u32 num_on_large_pages = 0;
    for (const PSAPI_WORKING_SET_EX_INFORMATION& x : info)
        num_on_large_pages += x.VirtualAttributes.Valid && x.VirtualAttributes.LargePage;
    return (double)num_on_large_pages / (double)objects.size();
}
#elifdef __linux__
template<typename T>
double share_on_superpages(const Array<T*>& objects)
{
    const auto [lowest, highest] = std::minmax_element(objects.begin(), objects.end());
    const auto first = (unsigned long)*lowest, last = (unsigned long)*highest;
    std::FILE* const f = std::fopen("/proc/self/smaps", "r");
    fm_assert(f);
    char line[512];
    bool is_in_range = false;
    unsigned long start = 0, end = 0, kib = 0, rss_kib = 0, huge_page_kib = 0;
    while (std::fgets(line, sizeof line, f))
    {
        if (std::sscanf(line, "%lx-%lx", &start, &end) == 2)
            is_in_range = start <= last && end > first;
        else if (is_in_range && std::sscanf(line, "Rss: %lu kB", &kib) == 1)
            rss_kib += kib;
        else if (is_in_range && std::sscanf(line, "AnonHugePages: %lu kB", &kib) == 1)
            huge_page_kib += kib;
    }
    std::fclose(f);
    return rss_kib ? (double)huge_page_kib / (double)rss_kib : 0;
}
#else
template<typename T>
double share_on_superpages(const Array<T*>&)
{
    return -1;
}
#endif

// Returns n elements on pages of their own. glibc would serve them from the heap an earlier case freed, so their
// page size would depend on the cases run before.
template<typename T>
Array<T> mapped_array(u32 n)
{
    const usize bytes = (usize)n * sizeof(T);
    char* const p = virtual_memory::map_pages(bytes, usize{2} << 20);
#if defined __linux__ && defined MADV_HUGEPAGE
    (void)madvise(p, bytes, MADV_HUGEPAGE);
#endif
    return Array<T>{start_lifetime_as_array<T>(p, n), n, [](T* data, usize size) {
        virtual_memory::unmap_pages(reinterpret_cast<char*>(data), size * sizeof(T));
    }};
}

template<usize BufferBytes = object_bytes, typename Resource>
allocated_object* allocate_object(Resource& r)
    requires (BufferBytes >= object_bytes)
{
    auto* const p = ::new (r.template allocate<BufferBytes, object_align>()) allocated_object;
    p->words[0] = 0;
    return p;
}

template<usize BufferBytes = object_bytes, typename Resource>
void deallocate_object(Resource& r, allocated_object* p) noexcept
{
    r.template deallocate<BufferBytes, object_align>(p);
}

template<typename Resource>
Array<allocated_object*> allocate_objects(Resource& r, u32 n)
{
    Array<allocated_object*> objects = mapped_array<allocated_object*>(n);
    for (u32 i = 0; i < n; i++)
        objects[i] = allocate_object(r);
    return objects;
}

template<typename Resource>
void deallocate_objects(Resource& r, const Array<allocated_object*>& objects) noexcept
{
    for (allocated_object* p : objects)
        deallocate_object(r, p);
}

Array<u32> shuffled_indices(u32 n, std::mt19937_64& rng)
{
    Array<u32> indices = mapped_array<u32>(n);
    for (u32 i = 0; i < n; i++)
        indices[i] = i;
    std::shuffle(indices.begin(), indices.end(), rng);
    return indices;
}

template<typename Resource>
void Slab_Pairs(benchmark::State& state)
{
    Resource r;
    allocated_object* const live_object = allocate_object(r);
    for (auto _ : state)
    {
        allocated_object* p = allocate_object(r);
        benchmark::DoNotOptimize(p);
        deallocate_object(r, p);
    }
    deallocate_object(r, live_object);
    state.SetItemsProcessed(state.iterations());
}

template<typename Resource>
void Slab_PairsThroughAllocator(benchmark::State& state)
{
    Resource r;
    const slab::allocator<allocated_object, Resource> a{&r};
    void* const live_object = a.allocate();
    for (auto _ : state)
    {
        void* p = a.allocate();
        benchmark::DoNotOptimize(p);
        a.deallocate(p);
    }
    a.deallocate(live_object);
    state.SetItemsProcessed(state.iterations());
}

template<typename Resource>
void Slab_PairsThroughStdAllocator(benchmark::State& state)
{
    Resource r;
    slab::std_allocator<allocated_object, Resource> a{&r};
    allocated_object* const live_object = a.allocate(1);
    for (auto _ : state)
    {
        allocated_object* p = a.allocate(1);
        benchmark::DoNotOptimize(p);
        a.deallocate(p, 1);
    }
    a.deallocate(live_object, 1);
    state.SetItemsProcessed(state.iterations());
}

template<typename Resource, u32 N>
void Slab_AllocateThenDeallocate(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = mapped_array<allocated_object*>(N);
    const auto allocate_then_deallocate = [&] [[fm_always_inline]] () {
        for (u32 i = 0; i < N; i++)
            objects[i] = allocate_object(r);
        benchmark::ClobberMemory();
        for (u32 i = 0; i < N; i++)
            deallocate_object(r, objects[i]);
    };
    // Keeps arena reservation, pool creation and first slab commits out of the timed loop.
    allocate_then_deallocate();
    for (auto _ : state)
        allocate_then_deallocate();
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N, usize BufferBytes = object_bytes>
void Slab_ContendedAllocateThenDeallocate(benchmark::State& state)
{
    static Resource r;
    allocated_object* objects[N];
    const auto allocate_then_deallocate = [&] [[fm_always_inline]] () {
        for (u32 i = 0; i < N; i++)
            objects[i] = allocate_object<BufferBytes>(r);
        benchmark::ClobberMemory();
        for (u32 i = 0; i < N; i++)
            deallocate_object<BufferBytes>(r, objects[i]);
    };
    allocate_then_deallocate();
    for (auto _ : state)
        allocate_then_deallocate();
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N, usize BufferBytes = object_bytes>
void Slab_ContendedRandomReplacement(benchmark::State& state)
{
    static_assert(std::has_single_bit(N));
    static Resource r;
    static void* slots[N];
    // Google Benchmark's threads wait for each other on entering and leaving the timed loop.
    if (state.thread_index() == 0)
        for (void*& slot : slots)
            slot = allocate_object<BufferBytes>(r);
    u64 xorshift_state = 0x9e3779b97f4a7c15 * (u64)(state.thread_index() + 1);
    for (auto _ : state)
    {
        xorshift_state ^= xorshift_state << 13;
        xorshift_state ^= xorshift_state >> 7;
        xorshift_state ^= xorshift_state << 17;
        auto* const p = allocate_object<BufferBytes>(r);
        void*& slot = slots[xorshift_state & (N - 1)];
        void* const replaced_object = atomic_exchange(&slot, static_cast<void*>(p), memory_order::acq_rel);
        deallocate_object<BufferBytes>(r, static_cast<allocated_object*>(replaced_object));
    }
    if (state.thread_index() == 0)
        for (void* slot : slots)
            deallocate_object<BufferBytes>(r, static_cast<allocated_object*>(slot));
    state.SetItemsProcessed(state.iterations());
}

template<typename Resource, u32 N, usize BufferBytes = object_bytes>
void Slab_ContendedProducerConsumer(benchmark::State& state)
{
    static_assert(std::has_single_bit(N));
    constexpr u32 max_consumers = 23;
    static Resource r;
    // Every thread runs the same number of iterations, so every ring is empty when the timed loop ends.
    static void* rings[max_consumers][N];
    const u32 num_consumers = (u32)state.threads() - 1;
    fm_assert(num_consumers >= 1 && num_consumers <= max_consumers);
    u32 i = 0;
    if (state.thread_index() == 0)
    {
        r.template deallocate<BufferBytes, object_align>(r.template allocate<BufferBytes, object_align>());
        for (auto _ : state)
        {
            for (u32 c = 0; c < num_consumers; c++)
            {
                void*& slot = rings[c][i];
                while (atomic_load(&slot, memory_order::acquire))
                    cpu_relax();
                void* const p = r.template allocate<BufferBytes, object_align>();
                *static_cast<u64*>(p) = 0;
                atomic_store(&slot, p, memory_order::release);
            }
            i = (i + 1) & (N - 1);
        }
        state.SetItemsProcessed(state.iterations() * num_consumers);
    }
    else
    {
        void** const ring = rings[state.thread_index() - 1];
        for (auto _ : state)
        {
            void* p;
            while (!(p = atomic_load(&ring[i], memory_order::acquire)))
                cpu_relax();
            atomic_store(&ring[i], nullptr, memory_order::release);
            r.template deallocate<BufferBytes, object_align>(p);
            i = (i + 1) & (N - 1);
        }
    }
}

template<typename Resource, u32 N>
void Slab_ContendedPerThreadReplacement(benchmark::State& state, double remote_free_share)
{
    static_assert(std::has_single_bit(N));
    constexpr u32 max_threads = 24, ring_size = 1024;
    static Resource r;
    // Thread t hands buffers to thread t + 1 through rings[t + 1]. Each thread empties its own ring after the
    // timed loop, which no thread leaves before every thread has stopped handing buffers.
    static void* rings[max_threads][ring_size];
    const u32 num_threads = (u32)state.threads(), thread_index = (u32)state.thread_index();
    fm_assert(num_threads >= 2 && num_threads <= max_threads);
    void** const incoming_ring = rings[thread_index];
    void** const outgoing_ring = rings[(thread_index + 1) % num_threads];
    const u32 remote_free_threshold = (u32)(remote_free_share * (1 << 24));
    allocated_object* slots[N];
    for (allocated_object*& slot : slots)
        slot = allocate_object(r);
    u64 xorshift_state = 0x9e3779b97f4a7c15 * (u64)(thread_index + 1);
    u32 incoming_index = 0, outgoing_index = 0;
    u64 num_buffers_handed = 0;
    const auto free_incoming_buffers = [&] [[fm_always_inline]] () {
        while (void* const p = atomic_load(&incoming_ring[incoming_index], memory_order::acquire))
        {
            atomic_store(&incoming_ring[incoming_index], nullptr, memory_order::release);
            deallocate_object(r, static_cast<allocated_object*>(p));
            incoming_index = (incoming_index + 1) & (ring_size - 1);
        }
    };
    for (auto _ : state)
    {
        xorshift_state ^= xorshift_state << 13;
        xorshift_state ^= xorshift_state >> 7;
        xorshift_state ^= xorshift_state << 17;
        allocated_object* const p = std::exchange(slots[xorshift_state & (N - 1)], allocate_object(r));
        void*& outgoing_slot = outgoing_ring[outgoing_index];
        // A full ring makes this thread free the buffer itself, so the counter reports the share reached.
        if ((u32)(xorshift_state >> 40) < remote_free_threshold &&
            !atomic_load(&outgoing_slot, memory_order::acquire))
        {
            atomic_store(&outgoing_slot, p, memory_order::release);
            outgoing_index = (outgoing_index + 1) & (ring_size - 1);
            num_buffers_handed++;
        }
        else
            deallocate_object(r, p);
        free_incoming_buffers();
    }
    free_incoming_buffers();
    for (allocated_object* slot : slots)
        deallocate_object(r, slot);
    state.SetItemsProcessed(state.iterations());
    state.counters["remote_free_share"] = benchmark::Counter(
        (double)num_buffers_handed / (double)state.iterations(), benchmark::Counter::kAvgThreads);
}

template<typename Resource, u32 N>
void Slab_ShuffledDeallocate(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    const Array<u32> order = shuffled_indices(N, rng);
    for (auto _ : state)
    {
        Time start_time = Time::now();
        for (u32 i = 0; i < N; i++)
            deallocate_object(r, objects[order[i]]);
        benchmark::ClobberMemory();
        state.SetIterationTime((double)start_time.update().stamp * 1e-9);
        for (u32 i = 0; i < N; i++)
            objects[i] = allocate_object(r);
        benchmark::ClobberMemory();
    }
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_ShuffledDeallocateThenAllocate(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    const Array<u32> order = shuffled_indices(N, rng);
    for (auto _ : state)
    {
        for (u32 i = 0; i < N; i++)
            deallocate_object(r, objects[order[i]]);
        benchmark::ClobberMemory();
        for (u32 i = 0; i < N; i++)
            objects[i] = allocate_object(r);
        benchmark::ClobberMemory();
    }
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_RandomReplacement(benchmark::State& state)
{
    constexpr u32 num_replacements_per_iteration = N < 4096 ? N : 4096, num_iterations_before_repeat = 16;
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    Array<u32> indices = mapped_array<u32>(N);
    for (u32 i = 0; i < N; i++)
        indices[i] = i;
    Array<u32> replaced_indices = mapped_array<u32>(num_iterations_before_repeat * num_replacements_per_iteration);
    for (u32 k = 0; k < num_iterations_before_repeat; k++)
        for (u32 i = 0; i < num_replacements_per_iteration; i++)
        {
            std::swap(indices[i], indices[std::uniform_int_distribution<u32>{i, N - 1}(rng)]);
            replaced_indices[k * num_replacements_per_iteration + i] = indices[i];
        }
    u32 first = 0;
    for (auto _ : state)
    {
        const u32* const batch = replaced_indices.data() + first;
        for (u32 i = 0; i < num_replacements_per_iteration; i++)
            deallocate_object(r, objects[batch[i]]);
        benchmark::ClobberMemory();
        for (u32 i = 0; i < num_replacements_per_iteration; i++)
            objects[batch[i]] = allocate_object(r);
        benchmark::ClobberMemory();
        first = (first + num_replacements_per_iteration) % (u32)replaced_indices.size();
    }
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * num_replacements_per_iteration);
}

template<typename Resource>
Array<allocated_object*> allocate_and_replace_half(Resource& r, u32 n)
{
    Array<allocated_object*> objects = allocate_objects(r, n);
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    Array<u32> order = shuffled_indices(n, rng);
    for (u32 i = 0; i < n / 2; i++)
        deallocate_object(r, objects[order[i]]);
    std::shuffle(order.begin(), order.begin() + n / 2, rng);
    for (u32 i = 0; i < n / 2; i++)
        objects[order[i]] = allocate_object(r);
    return objects;
}

template<typename Resource, u32 N>
void Slab_ReadAfterReplacingHalf(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_and_replace_half(r, N);
    for (u32 i = 0; i < N; i++)
        objects[i]->words[0] = i;
    for (auto _ : state)
    {
        u64 sum = 0;
        for (const allocated_object* p : objects)
            sum += p->words[0];
        benchmark::DoNotOptimize(sum);
    }
    state.counters["superpage_share"] = share_on_superpages(objects);
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_ReadWholeObjectsAfterReplacingHalf(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_and_replace_half(r, N);
    for (u32 i = 0; i < N; i++)
        for (u32 k = 0; k < 8; k++)
            objects[i]->words[k] = i + k;
    for (auto _ : state)
    {
        u64 sum = 0;
        for (const allocated_object* p : objects)
            for (u32 k = 0; k < 8; k++)
                sum += p->words[k];
        benchmark::DoNotOptimize(sum);
    }
    state.counters["superpage_share"] = share_on_superpages(objects);
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_ReadInAllocationOrder(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    for (u32 i = 0; i < N; i++)
        objects[i]->words[0] = i;
    for (auto _ : state)
    {
        u64 sum = 0;
        for (const allocated_object* p : objects)
            sum += p->words[0];
        benchmark::DoNotOptimize(sum);
    }
    state.counters["superpage_share"] = share_on_superpages(objects);
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_ReadInRandomOrder(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    for (u32 i = 0; i < N; i++)
        objects[i]->words[0] = i;
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    std::shuffle(objects.begin(), objects.end(), rng);
    for (auto _ : state)
    {
        u64 sum = 0;
        for (const allocated_object* p : objects)
            sum += p->words[0];
        benchmark::DoNotOptimize(sum);
    }
    state.counters["superpage_share"] = share_on_superpages(objects);
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_ReadWholeObjectsInRandomOrder(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    for (u32 i = 0; i < N; i++)
        for (u32 k = 0; k < 8; k++)
            objects[i]->words[k] = i + k;
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    std::shuffle(objects.begin(), objects.end(), rng);
    for (auto _ : state)
    {
        u64 sum = 0;
        for (const allocated_object* p : objects)
            for (u32 k = 0; k < 8; k++)
                sum += p->words[k];
        benchmark::DoNotOptimize(sum);
    }
    state.counters["superpage_share"] = share_on_superpages(objects);
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * N);
}

// Allocations of 8 to 256 bytes in the world_load_generated and json_atlas_defs traces, by requested size.
// Smaller ones are left out, since each object holds a u64.
constexpr usize mixed_sizes[] = {8,  16,  17,  19,  23,  24,  31,  32,  48,  56,  64,  72,  80,  88,
                                 96, 104, 112, 120, 128, 144, 152, 168, 192, 208, 224, 240, 248};
constexpr double mixed_size_weights[] = {84, 569,  28, 2,  2,    20782, 17, 2676, 987, 1, 25,  14080, 5, 6905,
                                         58, 1024, 4,  27, 4097, 5,     1024, 2,  21,  1,  257, 24,   11};
static_assert(std::size(mixed_sizes) == std::size(mixed_size_weights));
constexpr u32 num_mixed_sizes = std::size(mixed_sizes);

template<usize Size> struct mixed_size_object { char bytes[Size]; };

template<typename Resource, usize... I>
u64* allocate_mixed_size(Resource& r, u32 size_index, std::index_sequence<I...>)
{
    void* p = nullptr;
    ((size_index == I ? (void)(p = r.template allocate<mixed_sizes[I], 1, mixed_size_object<mixed_sizes[I]>>())
                      : (void)0),
     ...);
    auto* const object = static_cast<u64*>(p);
    *object = 0;
    return object;
}

template<typename Resource, usize... I>
void deallocate_mixed_size(Resource& r, u64* p, u32 size_index, std::index_sequence<I...>) noexcept
{
    ((size_index == I ? r.template deallocate<mixed_sizes[I], 1, mixed_size_object<mixed_sizes[I]>>(p) : (void)0),
     ...);
}

template<typename Resource, u32 N>
void Slab_MixedSizes(benchmark::State& state)
{
    constexpr auto sizes = std::make_index_sequence<num_mixed_sizes>{};
    Resource r;
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    std::discrete_distribution<u32> size_distribution{std::begin(mixed_size_weights), std::end(mixed_size_weights)};
    Array<u64*> objects = mapped_array<u64*>(N);
    Array<u8> size_indices = mapped_array<u8>(N);
    for (u32 i = 0; i < N; i++)
    {
        size_indices[i] = (u8)size_distribution(rng);
        objects[i] = allocate_mixed_size(r, size_indices[i], sizes);
    }
    Array<u32> order = shuffled_indices(N, rng);
    for (u32 i = 0; i < N / 2; i++)
        deallocate_mixed_size(r, objects[order[i]], size_indices[order[i]], sizes);
    std::shuffle(order.begin(), order.begin() + N / 2, rng);
    for (u32 i = 0; i < N / 2; i++)
    {
        size_indices[order[i]] = (u8)size_distribution(rng);
        objects[order[i]] = allocate_mixed_size(r, size_indices[order[i]], sizes);
    }
    for (u32 i = 0; i < N; i++)
        *objects[i] = i;
    Array<u64*> read_order = mapped_array<u64*>(N);
    std::copy_n(objects.begin(), N, read_order.begin());
    std::shuffle(read_order.begin(), read_order.end(), rng);
    for (auto _ : state)
    {
        u64 sum = 0;
        for (const u64* p : read_order)
            sum += *p;
        benchmark::DoNotOptimize(sum);
    }
    state.counters["superpage_share"] = share_on_superpages(read_order);
    for (u32 i = 0; i < N; i++)
        deallocate_mixed_size(r, objects[i], size_indices[i], sizes);
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N>
void Slab_PairsWithLiveBuffers(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N + 1);
    for (auto _ : state)
    {
        allocated_object* p = allocate_object(r);
        benchmark::DoNotOptimize(p);
        deallocate_object(r, p);
    }
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations());
}

template<typename Resource, u32 N>
void Slab_OneFreeBufferPerWord(benchmark::State& state)
{
    Resource r;
    Array<allocated_object*> objects = allocate_objects(r, N);
    for (auto _ : state)
    {
        for (u32 i = 0; i < N; i += 64)
            deallocate_object(r, objects[i]);
        benchmark::DoNotOptimize(r.template num_allocated_buffers<object_bytes, object_align>());
        Time start_time = Time::now();
        for (u32 i = 0; i < N; i += 64)
            objects[i] = allocate_object(r);
        benchmark::ClobberMemory();
        state.SetIterationTime((double)start_time.update().stamp * 1e-9);
    }
    deallocate_objects(r, objects);
    state.SetItemsProcessed(state.iterations() * (N / 64));
}

template<typename Resource, u32 N>
void Slab_TwoPoolsFilledInTurn(benchmark::State& state)
{
    Resource r;
    Array<void*> buffers = mapped_array<void*>(N);
    const auto fill_both_pools_in_turn = [&] [[fm_always_inline]] () {
        for (u32 i = 0; i < N; i++)
            buffers[i] = r.template allocate<object_bytes, object_align>();
        benchmark::ClobberMemory();
        for (u32 i = 0; i < N; i++)
            r.template deallocate<object_bytes, object_align>(buffers[i]);
        for (u32 i = 0; i < N; i++)
            buffers[i] = r.template allocate<larger_object_bytes, larger_object_align>();
        benchmark::ClobberMemory();
        for (u32 i = 0; i < N; i++)
            r.template deallocate<larger_object_bytes, larger_object_align>(buffers[i]);
    };
    fill_both_pools_in_turn();
    for (auto _ : state)
        fill_both_pools_in_turn();
    state.SetItemsProcessed(state.iterations() * 2 * N);
}

template<typename Resource, u32 N>
void Slab_VectorPushBack(benchmark::State& state)
{
    using allocator = slab::std_allocator<u64, Resource>;
    Resource r;
    const auto push_back_n_elements = [&] [[fm_always_inline]] () {
        std::vector<u64, allocator> v{allocator{&r}};
        for (u32 i = 0; i < N; i++)
            v.push_back(i);
        benchmark::DoNotOptimize(v.data());
    };
    push_back_n_elements();
    for (auto _ : state)
        push_back_n_elements();
    state.SetItemsProcessed(state.iterations() * N);
}

// With IsSizeHidden the compiler can't see N, so allocation takes the path for sizes known only at run time.
template<typename Resource, u32 N, bool IsSizeHidden>
void Slab_ShortLivedVector(benchmark::State& state)
{
    using allocator = slab::std_allocator<u64, Resource>;
    Resource r;
    std::vector<u64, allocator>(N, allocator{&r});
    for (auto _ : state)
    {
        u32 n = N;
        if constexpr (IsSizeHidden)
            benchmark::DoNotOptimize(n);
        std::vector<u64, allocator> v(n, allocator{&r});
        benchmark::DoNotOptimize(v.data());
    }
    state.SetItemsProcessed(state.iterations());
}

enum class array_size_source : u8 { constant, hidden, computed_from_pointer };

template<typename Resource, u32 N, array_size_source Source = array_size_source::constant>
void Slab_ShortLivedArray(benchmark::State& state)
{
    constexpr usize bytes = N * sizeof(u64);
    Resource r;
    r.template deallocate_array<alignof(u64)>(r.template allocate_array<alignof(u64)>(bytes), bytes);
    usize hidden_bytes = bytes, zero = 0;
    benchmark::DoNotOptimize(hidden_bytes);
    benchmark::DoNotOptimize(zero);
    for (auto _ : state)
    {
        if constexpr (Source == array_size_source::constant)
        {
            void* p = r.template allocate_array<alignof(u64)>(bytes);
            benchmark::DoNotOptimize(p);
            r.template deallocate_array<alignof(u64)>(p, bytes);
        }
        else
        {
            void* p = r.template allocate_array<alignof(u64)>(hidden_bytes);
            benchmark::DoNotOptimize(p);
            usize freed_bytes = hidden_bytes;
            // Makes the size depend on p, as libstdc++'s vector capacity does.
            if constexpr (Source == array_size_source::computed_from_pointer)
                freed_bytes |= (uptr)p & zero;
            r.template deallocate_array<alignof(u64)>(p, freed_bytes);
        }
    }
    state.SetItemsProcessed(state.iterations());
}

template<typename Resource> constexpr bool has_arena = requires (const Resource& r) { r.arena(); };

template<typename Resource>
void* allocate_array(Resource& r, u32 bytes)
{
    void* const p = r.template allocate_array<alignof(u64)>(bytes);
    ::new (p) u64{bytes};
    return p;
}

template<typename Resource>
void deallocate_array(Resource& r, void* p, u32 bytes) noexcept
{
    r.template deallocate_array<alignof(u64)>(p, bytes);
}

u32 random_array_extent_bytes(std::mt19937_64& rng, double max_bytes = slab::tunables{}.max_array_extent_bytes)
{
    constexpr double min_bytes = slab::detail::max_array_size_class_bytes + 8;
    std::uniform_real_distribution<double> exponent{0, std::log2(max_bytes / min_bytes)};
    return (u32)(min_bytes * std::exp2(exponent(rng))) / 8 * 8;
}

// Returns random array sizes whose extents' total first reaches freed_byte_decommit_threshold at the last one.
Array<u32> mixed_large_array_bytes()
{
    constexpr double max_bytes = 2 << 20;
    constexpr u64 threshold = slab::tunables{}.freed_byte_decommit_threshold, max_extent_overhead_bytes = 16 << 10;
    const auto generate_sizes = [&](u32* sizes) -> u32 {
        std::mt19937_64 rng{0x9e3779b97f4a7c15};
        u32 count = 0;
        u64 total_bytes = 0;
        while (total_bytes + (count + 1) * max_extent_overhead_bytes + (u64)max_bytes < threshold)
        {
            const u32 bytes = random_array_extent_bytes(rng, max_bytes);
            if (sizes)
                sizes[count] = bytes;
            total_bytes += bytes;
            count++;
        }
        if (sizes)
            sizes[count] = (u32)(threshold - total_bytes);
        return count + 1;
    };
    Array<u32> sizes = mapped_array<u32>(generate_sizes(nullptr));
    generate_sizes(sizes.data());
    return sizes;
}

template<typename Resource, u32 N>
void Slab_RandomArrayReplacement(benchmark::State& state)
{
    constexpr u32 num_replacements_per_iteration = 64, num_iterations_before_repeat = 16;
    constexpr u32 num_replacements = num_iterations_before_repeat * num_replacements_per_iteration;
    // Both allocators take thousands of iterations to reach a steady time per iteration.
    constexpr u32 num_warmup_iterations = 192 * num_iterations_before_repeat;
    Resource r;
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    Array<void*> arrays = mapped_array<void*>(N);
    Array<u32> array_bytes = mapped_array<u32>(N);
    for (u32 i = 0; i < N; i++)
    {
        array_bytes[i] = random_array_extent_bytes(rng);
        arrays[i] = allocate_array(r, array_bytes[i]);
    }
    Array<u32> replaced_indices = mapped_array<u32>(num_replacements);
    Array<u32> replacement_bytes = mapped_array<u32>(num_replacements);
    for (u32 i = 0; i < num_replacements; i++)
    {
        replaced_indices[i] = std::uniform_int_distribution<u32>{0, N - 1}(rng);
        replacement_bytes[i] = random_array_extent_bytes(rng);
    }
    u32 first = 0;
    const auto replace_arrays = [&] [[fm_always_inline]] () {
        for (u32 i = first; i < first + num_replacements_per_iteration; i++)
        {
            const u32 k = replaced_indices[i];
            deallocate_array(r, arrays[k], array_bytes[k]);
            array_bytes[k] = replacement_bytes[i];
            arrays[k] = allocate_array(r, array_bytes[k]);
        }
        first = (first + num_replacements_per_iteration) % num_replacements;
    };
    for (u32 i = 0; i < num_warmup_iterations; i++)
        replace_arrays();
    u64 num_passes_before = 0, num_extents_decommitted_before = 0, num_superpage_recommits_before = 0;
    u32 bump_offset_before = 0;
    if constexpr (has_arena<Resource>)
    {
        num_passes_before = r.arena().num_automatic_decommit_passes;
        num_extents_decommitted_before = r.arena().num_extents_decommitted;
        num_superpage_recommits_before = r.arena().num_superpage_recommits;
        bump_offset_before = r.arena().bump_offset;
    }
    for (auto _ : state)
        replace_arrays();
    double num_passes = 0, num_extents_decommitted = 0, num_superpage_recommits = 0, bump_offset_growth_mib = 0;
    if constexpr (has_arena<Resource>)
    {
        num_passes = (double)(r.arena().num_automatic_decommit_passes - num_passes_before);
        num_extents_decommitted = (double)(r.arena().num_extents_decommitted - num_extents_decommitted_before);
        num_superpage_recommits = (double)(r.arena().num_superpage_recommits - num_superpage_recommits_before);
        bump_offset_growth_mib = (double)(r.arena().bump_offset - bump_offset_before) * 16 / (1 << 20);
    }
    state.counters["automatic_decommit_passes"] = benchmark::Counter{num_passes, benchmark::Counter::kAvgIterations};
    state.counters["extents_decommitted"] = benchmark::Counter{num_extents_decommitted,
                                                                benchmark::Counter::kAvgIterations};
    state.counters["superpage_recommits"] = benchmark::Counter{num_superpage_recommits,
                                                                benchmark::Counter::kAvgIterations};
    state.counters["bump_offset_growth_mib"] = bump_offset_growth_mib;
    u64 live_array_bytes = 0;
    for (u32 i = 0; i < N; i++)
    {
        live_array_bytes += array_bytes[i];
        deallocate_array(r, arrays[i], array_bytes[i]);
    }
    state.counters["live_array_mib"] = (double)live_array_bytes / (1 << 20);
    // The CSV header lists only the first row's counters, so new_delete rows report 0.
    if constexpr (has_arena<Resource>)
        state.counters["bump_offset_mib"] = (double)r.arena().bump_offset * 16 / (1 << 20);
    else
        state.counters["bump_offset_mib"] = 0;
    state.SetItemsProcessed(state.iterations() * num_replacements_per_iteration);
}

// Each array's first 4 bytes hold its size, since any thread can free it.
template<typename Resource, u32 N>
void Slab_ContendedRandomArrayReplacement(benchmark::State& state)
{
    static_assert(std::has_single_bit(N));
    constexpr u32 num_sizes = 1024;
    static Resource r;
    static void* slots[N];
    std::mt19937_64 rng{0x9e3779b97f4a7c15 * (u64)(state.thread_index() + 1)};
    Array<u32> sizes = mapped_array<u32>(num_sizes);
    for (u32& size : sizes)
        size = random_array_extent_bytes(rng);
    const auto allocate = [&] [[fm_always_inline]] (u32 bytes) -> void* {
        void* const p = allocate_array(r, bytes);
        *static_cast<u32*>(p) = bytes;
        return p;
    };
    const auto deallocate = [&] [[fm_always_inline]] (void* p) {
        deallocate_array(r, p, *static_cast<u32*>(p));
    };
    if (state.thread_index() == 0)
        for (u32 i = 0; i < N; i++)
            slots[i] = allocate(sizes[i % num_sizes]);
    u32 i = 0;
    u64 xorshift_state = 0x9e3779b97f4a7c15 * (u64)(state.thread_index() + 1);
    for (auto _ : state)
    {
        xorshift_state ^= xorshift_state << 13;
        xorshift_state ^= xorshift_state >> 7;
        xorshift_state ^= xorshift_state << 17;
        void* const p = allocate(sizes[i++ % num_sizes]);
        deallocate(atomic_exchange(&slots[xorshift_state & (N - 1)], p, memory_order::acq_rel));
    }
    if (state.thread_index() == 0)
        for (void* p : slots)
            deallocate(p);
    state.SetItemsProcessed(state.iterations());
}

// Each thread allocates N arrays of 32 to 256 KiB and frees them, like a program's temporary arrays.
template<u32 N, bool IsEveryCacheLineWritten, typename Resource>
void allocate_then_deallocate_arrays(benchmark::State& state, Resource& r)
{
    constexpr u32 num_sizes = 1024;
    static_assert(num_sizes % N == 0);
    std::mt19937_64 rng{0x9e3779b97f4a7c15 * (u64)(state.thread_index() + 1)};
    Array<u32> sizes = mapped_array<u32>(num_sizes);
    for (u32& size : sizes)
        size = random_array_extent_bytes(rng, 256 << 10);
    char* arrays[N];
    u32 i = 0;
    for (auto _ : state)
    {
        for (u32 k = 0; k < N; k++)
        {
            const u32 bytes = sizes[i + k];
            arrays[k] = static_cast<char*>(allocate_array(r, bytes));
            for (u32 j = 0; j < (IsEveryCacheLineWritten ? bytes : 1); j += 64)
                arrays[k][j] = (char)j;
        }
        benchmark::ClobberMemory();
        for (u32 k = 0; k < N; k++)
            deallocate_array(r, arrays[k], sizes[i + k]);
        i = (i + N) % num_sizes;
    }
    state.SetItemsProcessed(state.iterations() * N);
}

template<typename Resource, u32 N, bool IsEveryCacheLineWritten>
void Slab_ContendedAllocateThenDeallocateArrays(benchmark::State& state)
{
    static Resource r;
    allocate_then_deallocate_arrays<N, IsEveryCacheLineWritten>(state, r);
}

template<typename Resource> Resource* resource_of_current_run;

// Every run starts with a new allocator, so its first arrays are in memory that no earlier run wrote to.
template<typename Resource, u32 N>
void Slab_ContendedAllocateThenDeallocateArraysInNewAllocator(benchmark::State& state)
{
    allocate_then_deallocate_arrays<N, true>(state, *resource_of_current_run<Resource>);
}

// Each allocation fits neither a listed freed array nor a free extent, so allocate_extent() first coalesces
// the array of the other size, freed just before.
template<typename Resource>
void Slab_ArrayReallocatedBetweenTwoSizes(benchmark::State& state)
{
    constexpr u32 smaller_bytes = 48 << 10, larger_bytes = 64 << 10;
    static_assert(smaller_bytes > slab::detail::max_array_size_class_bytes);
    Resource r;
    void* p = allocate_array(r, smaller_bytes);
    const auto reallocate_twice = [&] [[fm_always_inline]] () {
        deallocate_array(r, p, smaller_bytes);
        p = allocate_array(r, larger_bytes);
        deallocate_array(r, p, larger_bytes);
        p = allocate_array(r, smaller_bytes);
    };
    reallocate_twice();
    for (auto _ : state)
        reallocate_twice();
    deallocate_array(r, p, smaller_bytes);
    state.SetItemsProcessed(state.iterations() * 2);
}

// Under decommit_policy::freed_byte_threshold, the large arrays add up to freed_byte_decommit_threshold, so
// each iteration's last free starts a pass. Watermarks start none while live small arrays hold more bytes.
template<typename Resource, u32 N, bool HasMixedSizes>
void Slab_ArraysInFragmentedHeap(benchmark::State& state)
{
    constexpr u32 small_array_bytes = 40 << 10, equal_large_array_bytes = 1 << 20;
    const Array<u32> mixed_sizes = HasMixedSizes ? mixed_large_array_bytes() : Array<u32>{};
    const u32 num_large_arrays =
        HasMixedSizes ? (u32)mixed_sizes.size()
                      : (u32)(slab::tunables{}.freed_byte_decommit_threshold / equal_large_array_bytes);
    const auto large_array_bytes = [&] [[fm_always_inline]] (u32 i) -> u32 {
        if constexpr (HasMixedSizes)
            return mixed_sizes[i];
        else
            return equal_large_array_bytes;
    };
    Resource r;
    Array<void*> small_arrays{NoInit, 2 * N};
    for (void*& p : small_arrays)
        p = allocate_array(r, small_array_bytes);
    for (u32 i = 0; i < 2 * N; i += 2)
        deallocate_array(r, small_arrays[i], small_array_bytes);
    // Zeroes the setup's count of freed bytes, which would call decommit_extents_on_free_lists() too early.
    if constexpr (has_arena<Resource>)
        r.release_unused_memory();
    Array<void*> large_arrays = mapped_array<void*>(num_large_arrays);
    const auto allocate_then_deallocate_large_arrays = [&] [[fm_always_inline]] () {
        for (u32 i = 0; i < num_large_arrays; i++)
            large_arrays[i] = allocate_array(r, large_array_bytes(i));
        for (u32 i = 0; i < num_large_arrays; i++)
            deallocate_array(r, large_arrays[i], large_array_bytes(i));
        if constexpr (has_arena<Resource>)
            fm_assert(r.arena().net_bytes_freed_since_decommitting == 0);
    };
    allocate_then_deallocate_large_arrays();
    for (auto _ : state)
        allocate_then_deallocate_large_arrays();
    for (u32 i = 1; i < 2 * N; i += 2)
        deallocate_array(r, small_arrays[i], small_array_bytes);
    state.SetItemsProcessed(state.iterations() * num_large_arrays);
}

// glibc raises its mmap and trim thresholds on freeing an mmapped chunk larger than the mmap threshold.
// Running each large-array workload once first gives every new_delete row the thresholds they all reach.
void warm_up_new_delete(const benchmark::State&)
{
    static bool is_done = false;
    if (!is_done)
    {
        is_done = true;
        using allocator = slab::std_allocator<u64, new_delete_resource>;
        new_delete_resource r;
        {
            std::vector<u64, allocator> v{allocator{&r}};
            for (u32 i = 0; i < 1048576; i++)
                v.push_back(i);
            benchmark::DoNotOptimize(v.data());
        }
        benchmark::DoNotOptimize(std::vector<u64, allocator>(2097152, allocator{&r}).data());
        // Draws sizes from Slab_RandomArrayReplacement<n>'s seed in its order, so they match the sizes it allocates.
        for (const u32 n : {16u, 256u})
        {
            std::mt19937_64 rng{0x9e3779b97f4a7c15};
            void* arrays[256];
            u32 array_bytes[256];
            for (u32 i = 0; i < n; i++)
            {
                array_bytes[i] = random_array_extent_bytes(rng);
                arrays[i] = allocate_array(r, array_bytes[i]);
            }
            for (u32 i = 0; i < 1024; i++)
            {
                const u32 k = std::uniform_int_distribution<u32>{0, n - 1}(rng);
                deallocate_array(r, arrays[k], array_bytes[k]);
                array_bytes[k] = random_array_extent_bytes(rng);
                arrays[k] = allocate_array(r, array_bytes[k]);
            }
            for (u32 i = 0; i < n; i++)
                deallocate_array(r, arrays[i], array_bytes[i]);
        }
        constexpr u32 large_array_bytes = 1 << 20;
        void* large_arrays[slab::tunables{}.freed_byte_decommit_threshold / large_array_bytes];
        for (void*& p : large_arrays)
            p = allocate_array(r, large_array_bytes);
        for (void* p : large_arrays)
            deallocate_array(r, p, large_array_bytes);
    }
}

template<typename Resource, u32 N>
void register_read_cases_with_n(const std::string& name)
{
    const std::string suffix = "/" + name + "/n:" + std::to_string(N);
    benchmark::RegisterBenchmark("Slab_ReadAfterReplacingHalf" + suffix, &Slab_ReadAfterReplacingHalf<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ReadWholeObjectsAfterReplacingHalf" + suffix,
                                 &Slab_ReadWholeObjectsAfterReplacingHalf<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ReadInAllocationOrder" + suffix, &Slab_ReadInAllocationOrder<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
}

template<typename Resource, u32 N>
void register_random_read_cases_with_n(const std::string& name)
{
    const std::string suffix = "/" + name + "/n:" + std::to_string(N);
    benchmark::RegisterBenchmark("Slab_ReadInRandomOrder" + suffix, &Slab_ReadInRandomOrder<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ReadWholeObjectsInRandomOrder" + suffix,
                                 &Slab_ReadWholeObjectsInRandomOrder<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_MixedSizes" + suffix, &Slab_MixedSizes<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
}

template<typename Resource, u32 N>
void register_mixed_sizes_case_with_n(const std::string& name)
{
    benchmark::RegisterBenchmark("Slab_MixedSizes/" + name + "/n:" + std::to_string(N), &Slab_MixedSizes<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
}

template<typename Resource>
void register_random_read_cases(const std::string& name)
{
    register_random_read_cases_with_n<Resource, 4096>(name);
    register_random_read_cases_with_n<Resource, 262144>(name);
    // 4194304 64-byte objects fill a 32-bit arena.
    if constexpr (sizeof(void*) > 4)
        register_random_read_cases_with_n<Resource, 4194304>(name);
}

template<typename Resource, u32 N>
void register_cases_with_n(const std::string& name)
{
    const std::string suffix = "/" + name + "/n:" + std::to_string(N);
    benchmark::RegisterBenchmark("Slab_AllocateThenDeallocate" + suffix, &Slab_AllocateThenDeallocate<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ShuffledDeallocate" + suffix, &Slab_ShuffledDeallocate<Resource, N>)
        ->Unit(benchmark::kMicrosecond)->UseManualTime();
    register_read_cases_with_n<Resource, N>(name);
    benchmark::RegisterBenchmark("Slab_TwoPoolsFilledInTurn" + suffix, &Slab_TwoPoolsFilledInTurn<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
}

template<typename Resource>
void register_vector_push_back_cases(const std::string& name)
{
    benchmark::RegisterBenchmark("Slab_VectorPushBack/" + name + "/n:100000", &Slab_VectorPushBack<Resource, 100000>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_VectorPushBack/" + name + "/n:262144", &Slab_VectorPushBack<Resource, 262144>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_VectorPushBack/" + name + "/n:1048576",
                                 &Slab_VectorPushBack<Resource, 1048576>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
}

template<typename Resource>
void register_short_lived_vector_cases(const std::string& name)
{
    benchmark::RegisterBenchmark("Slab_ShortLivedVector/" + name + "/n:8", &Slab_ShortLivedVector<Resource, 8, false>);
    benchmark::RegisterBenchmark("Slab_ShortLivedVector/" + name + "/n:64",
                                 &Slab_ShortLivedVector<Resource, 64, false>);
    benchmark::RegisterBenchmark("Slab_ShortLivedVector/" + name + "/n:8/size:hidden",
                                 &Slab_ShortLivedVector<Resource, 8, true>);
    benchmark::RegisterBenchmark("Slab_ShortLivedVector/" + name + "/n:64/size:hidden",
                                 &Slab_ShortLivedVector<Resource, 64, true>);
    benchmark::RegisterBenchmark("Slab_ShortLivedVector/" + name + "/n:524288",
                                 &Slab_ShortLivedVector<Resource, 524288, false>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ShortLivedVector/" + name + "/n:2097152",
                                 &Slab_ShortLivedVector<Resource, 2097152, false>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ShortLivedArray/" + name + "/n:8", &Slab_ShortLivedArray<Resource, 8>);
    benchmark::RegisterBenchmark("Slab_ShortLivedArray/" + name + "/n:64", &Slab_ShortLivedArray<Resource, 64>);
    benchmark::RegisterBenchmark("Slab_ShortLivedArray/" + name + "/n:8/size:hidden",
                                 &Slab_ShortLivedArray<Resource, 8, array_size_source::hidden>);
    benchmark::RegisterBenchmark("Slab_ShortLivedArray/" + name + "/n:8/size:computed_from_pointer",
                                 &Slab_ShortLivedArray<Resource, 8, array_size_source::computed_from_pointer>);
}

template<typename Resource>
void register_random_array_replacement_cases(const std::string& name)
{
    // Each call repeats the warm-up, so a fixed count avoids the calls that pick one to fill min_time.
    benchmark::RegisterBenchmark("Slab_RandomArrayReplacement/" + name + "/n:16",
                                 &Slab_RandomArrayReplacement<Resource, 16>)
        ->Setup(&warm_up_new_delete)->Iterations(1024)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_RandomArrayReplacement/" + name + "/n:256",
                                 &Slab_RandomArrayReplacement<Resource, 256>)
        ->Setup(&warm_up_new_delete)->Iterations(1024)->Unit(benchmark::kMicrosecond);
}

template<typename Resource>
void register_arrays_in_fragmented_heap_cases(const std::string& name)
{
    benchmark::RegisterBenchmark("Slab_ArraysInFragmentedHeap/" + name + "/n:0",
                                 &Slab_ArraysInFragmentedHeap<Resource, 0, false>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ArraysInFragmentedHeap/" + name + "/n:0/sizes:mixed",
                                 &Slab_ArraysInFragmentedHeap<Resource, 0, true>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ArraysInFragmentedHeap/" + name + "/n:2000",
                                 &Slab_ArraysInFragmentedHeap<Resource, 2000, false>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_ArraysInFragmentedHeap/" + name + "/n:2000/sizes:mixed",
                                 &Slab_ArraysInFragmentedHeap<Resource, 2000, true>)
        ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
    // 40000 arrays of 40 KiB fill a 32-bit arena.
    if constexpr (sizeof(void*) > 4)
        benchmark::RegisterBenchmark("Slab_ArraysInFragmentedHeap/" + name + "/n:20000",
                                     &Slab_ArraysInFragmentedHeap<Resource, 20000, false>)
            ->Setup(&warm_up_new_delete)->Unit(benchmark::kMicrosecond);
}

template<typename Resource>
void register_cases(const std::string& name)
{
    benchmark::RegisterBenchmark("Slab_Pairs/" + name, &Slab_Pairs<Resource>);
    benchmark::RegisterBenchmark("Slab_PairsThroughAllocator/" + name, &Slab_PairsThroughAllocator<Resource>);
    benchmark::RegisterBenchmark("Slab_PairsThroughStdAllocator/" + name, &Slab_PairsThroughStdAllocator<Resource>);
    register_vector_push_back_cases<Resource>(name);
    register_short_lived_vector_cases<Resource>(name);
    register_random_array_replacement_cases<Resource>(name);
    benchmark::RegisterBenchmark("Slab_ArrayReallocatedBetweenTwoSizes/" + name,
                                 &Slab_ArrayReallocatedBetweenTwoSizes<Resource>);
    register_cases_with_n<Resource, 4096>(name);
    register_cases_with_n<Resource, 262144>(name);
}

template<typename Resource>
void register_new_allocator_cases(const std::string& name)
{
    benchmark::Benchmark* const b = benchmark::RegisterBenchmark(
        "Slab_ContendedAllocateThenDeallocateArraysInNewAllocator/" + name + "/n:4",
        &Slab_ContendedAllocateThenDeallocateArraysInNewAllocator<Resource, 4>);
    b->Setup([](const benchmark::State&) { resource_of_current_run<Resource> = new Resource; });
    b->Teardown([](const benchmark::State&) {
        delete resource_of_current_run<Resource>;
        resource_of_current_run<Resource> = nullptr;
    });
    // With many more iterations, most arrays would reuse memory that is already in the CPU's caches.
    b->Iterations(16)->UseRealTime();
    for (int num_threads : {1, 2, 4, 8, 12, 16, 24})
        b->Threads(num_threads);
}

template<typename Resource>
void register_contended_cases(const std::string& name)
{
    for (benchmark::Benchmark* b : {
             benchmark::RegisterBenchmark("Slab_ContendedAllocateThenDeallocate/" + name + "/n:1",
                                          &Slab_ContendedAllocateThenDeallocate<Resource, 1>),
             benchmark::RegisterBenchmark("Slab_ContendedAllocateThenDeallocate/" + name + "/n:64",
                                          &Slab_ContendedAllocateThenDeallocate<Resource, 64>),
             benchmark::RegisterBenchmark("Slab_ContendedRandomReplacement/" + name + "/n:65536",
                                          &Slab_ContendedRandomReplacement<Resource, 65536>),
             // The thread cache holds no buffer over 8 KiB, so these rows' frees take the pool's lock.
             benchmark::RegisterBenchmark(
                 "Slab_ContendedAllocateThenDeallocate/" + name + "/n:64/buffer_bytes:16384",
                 &Slab_ContendedAllocateThenDeallocate<Resource, 64, 16384>),
             benchmark::RegisterBenchmark("Slab_ContendedRandomReplacement/" + name + "/n:1024/buffer_bytes:16384",
                                          &Slab_ContendedRandomReplacement<Resource, 1024, 16384>),
             benchmark::RegisterBenchmark("Slab_ContendedRandomArrayReplacement/" + name + "/n:256",
                                          &Slab_ContendedRandomArrayReplacement<Resource, 256>),
             benchmark::RegisterBenchmark("Slab_ContendedAllocateThenDeallocateArrays/" + name + "/n:4",
                                          &Slab_ContendedAllocateThenDeallocateArrays<Resource, 4, false>),
             benchmark::RegisterBenchmark(
                 "Slab_ContendedAllocateThenDeallocateArrays/" + name + "/n:4/every_cache_line_written",
                 &Slab_ContendedAllocateThenDeallocateArrays<Resource, 4, true>),
         })
    {
        b->UseRealTime();
        for (int num_threads : {1, 2, 4, 8, 12, 16, 24})
            b->Threads(num_threads);
    }
    for (benchmark::Benchmark* b : {
             benchmark::RegisterBenchmark("Slab_ContendedProducerConsumer/" + name + "/n:1024",
                                          &Slab_ContendedProducerConsumer<Resource, 1024>),
             // These rows' buffers come back to a slab that isn't full yet, so its owner still allocates from it.
             benchmark::RegisterBenchmark("Slab_ContendedProducerConsumer/" + name + "/n:64",
                                          &Slab_ContendedProducerConsumer<Resource, 64>),
             benchmark::RegisterBenchmark("Slab_ContendedProducerConsumer/" + name + "/n:1024/buffer_bytes:16",
                                          &Slab_ContendedProducerConsumer<Resource, 1024, 16>),
         })
    {
        b->UseRealTime();
        for (int num_threads : {2, 4, 8, 12, 16, 24})
            b->Threads(num_threads);
    }
    // Shares of frees made by a thread other than the allocating one, near candy_crush_saga, systemui and
    // system_server in the Android traces.
    constexpr std::pair<const char*, double> remote_free_shares[] = {{"0.005", .005}, {"0.1", .1}, {"0.175", .175}};
    for (auto [share_name, share] : remote_free_shares)
    {
        benchmark::Benchmark* const per_thread_replacement = benchmark::RegisterBenchmark(
            "Slab_ContendedPerThreadReplacement/" + name + "/n:4096/remote_free_share:" + share_name,
            &Slab_ContendedPerThreadReplacement<Resource, 4096>, share);
        per_thread_replacement->UseRealTime();
        for (int num_threads : {2, 4, 8, 12, 16, 24})
            per_thread_replacement->Threads(num_threads);
    }
}

template<typename Resource, u32 N>
void register_replacement_cases_with_n(const std::string& name)
{
    const std::string suffix = "/" + name + "/n:" + std::to_string(N);
    benchmark::RegisterBenchmark("Slab_ShuffledDeallocateThenAllocate" + suffix,
                                 &Slab_ShuffledDeallocateThenAllocate<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_RandomReplacement" + suffix, &Slab_RandomReplacement<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
}

template<typename Resource>
void register_replacement_cases(const std::string& name)
{
    register_replacement_cases_with_n<Resource, 2048>(name);
    register_replacement_cases_with_n<Resource, 4096>(name);
    register_replacement_cases_with_n<Resource, 65536>(name);
    register_replacement_cases_with_n<Resource, 262144>(name);
    if constexpr (sizeof(void*) > 4)
        register_replacement_cases_with_n<Resource, 4194304>(name);
}

template<typename Resource, u32 N>
void register_merge_cases_with_n(const std::string& name)
{
    const std::string suffix = "/" + name + "/n:" + std::to_string(N);
    benchmark::RegisterBenchmark("Slab_PairsWithLiveBuffers" + suffix, &Slab_PairsWithLiveBuffers<Resource, N>);
    benchmark::RegisterBenchmark("Slab_OneFreeBufferPerWord" + suffix, &Slab_OneFreeBufferPerWord<Resource, N>)
        ->Unit(benchmark::kMicrosecond)->UseManualTime();
}

template<typename Resource>
void register_merge_cases(const std::string& name)
{
    register_merge_cases_with_n<Resource, 4096>(name);
    register_merge_cases_with_n<Resource, 262144>(name);
    if constexpr (sizeof(void*) > 4)
        register_merge_cases_with_n<Resource, 4194304>(name);
}

#ifdef FM_SLAB_BENCH_LARGE_HEAP
// Two allocators take turns at allocating 256 MiB in arrays and freeing it all. Sharing free 2 MiB pages saves
// at most what this loses against the case where each allocator keeps its own.
template<typename Resource>
void Slab_GrowAndShrinkInTurns(benchmark::State& state)
{
    const usize array_bytes = (usize)state.range(0);
    const u32 num_arrays = (u32)((usize{256} << 20) / array_bytes);
    Resource resources[2];
    Array<char*> arrays = mapped_array<char*>(num_arrays);
    const auto grow_and_shrink = [&](Resource& r) {
        for (char*& p : arrays)
        {
            p = static_cast<char*>(r.template allocate_array<16>(array_bytes));
            for (usize i = 0; i < array_bytes; i += 4096)
                p[i] = 0;
        }
        benchmark::ClobberMemory();
        for (char* p : arrays)
            r.template deallocate_array<16>(p, array_bytes);
    };
    for (Resource& r : resources)
        grow_and_shrink(r);
    for (auto _ : state)
        for (Resource& r : resources)
            grow_and_shrink(r);
    state.SetBytesProcessed(state.iterations() * (i64{512} << 20));
}

template<typename Resource, bool HasLargeArrays>
void Slab_ReplacementInLargeHeap(benchmark::State& state)
{
    using clock = std::chrono::steady_clock;
    const auto ns_since = [](clock::time_point start) {
        return (double)std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - start).count();
    };
    constexpr u32 num_sizes = 4096, num_replacements_per_batch = 64;
    const u64 heap_bytes = (u64)state.range(0) << 30, seed = (u64)state.range(1);

    std::mt19937_64 size_rng{0x9e3779b97f4a7c15 + seed};
    Array<u32> sizes{ValueInit, num_sizes};
    u64 total_size = 0;
    for (u32& size : sizes)
    {
        if constexpr (HasLargeArrays)
            size = random_array_extent_bytes(size_rng, 1 << 20);
        else
            size = (u32)(16 * std::exp2(std::uniform_real_distribution<double>{0, 6}(size_rng))) / 8 * 8;
        total_size += size;
    }
    const u32 num_arrays = (u32)(heap_bytes / (total_size / num_sizes));

    Resource r;
    Array<u64*> arrays = mapped_array<u64*>(num_arrays);
    Array<u16> size_indices = mapped_array<u16>(num_arrays);
    u64 random_bits = 0x9e3779b97f4a7c15 * (seed + 1);
    const auto next_random_bits = [&] [[fm_always_inline]] () {
        return random_bits = random_bits * 6364136223846793005 + 1442695040888963407;
    };

    // Every array is written and read in full, as a program would do. Otherwise an allocator without a header
    // beside each array avoids cache misses that the program's own accesses would cause.
    const auto allocate_and_write_array = [&] [[fm_always_inline]] (u32 i, u64 size_index) {
        size_indices[i] = (u16)size_index;
        const u32 size = sizes[size_index];
        arrays[i] = static_cast<u64*>(allocate_array(r, size));
        std::fill_n(arrays[i], size / sizeof(u64), (u64)i);
    };
    const auto check_and_free_array = [&] [[fm_always_inline]] (u32 i) {
        const u32 size = sizes[size_indices[i]];
        u64 differing_bits = 0;
        for (u32 k = 0; k < size / sizeof(u64); k++)
            differing_bits |= arrays[i][k] ^ i;
        fm_assert(differing_bits == 0);
        deallocate_array(r, arrays[i], size);
    };

    const auto fill_start = clock::now();
    for (u32 i = 0; i < num_arrays; i++)
        allocate_and_write_array(i, next_random_bits() >> 52);
    const double fill_ns = ns_since(fill_start);

    const auto replace_arrays = [&] [[fm_always_inline]] (u32 count) {
        for (u32 k = 0; k < count; k++)
        {
            const u64 x = next_random_bits();
            const u32 i = (u32)((x >> 32) * num_arrays >> 32);
            check_and_free_array(i);
            allocate_and_write_array(i, x >> 20 & (num_sizes - 1));
        }
    };
    replace_arrays(num_arrays);

    for (auto _ : state)
        replace_arrays(num_replacements_per_batch);

    double max_batch_ns = 0;
    for (benchmark::IterationCount i = 0; i < state.max_iterations; i++)
    {
        const auto start = clock::now();
        replace_arrays(num_replacements_per_batch);
        max_batch_ns = std::max(max_batch_ns, ns_since(start));
    }

#ifdef __linux__
    unsigned long resident_pages = 0;
    std::FILE* const f = std::fopen("/proc/self/statm", "r");
    fm_assert(f);
    fm_assert(std::fscanf(f, "%*u %lu", &resident_pages) == 1);
    std::fclose(f);
    const double table_bytes = (double)num_arrays * (sizeof(void*) + sizeof(u16));
    const double resident_bytes = (double)resident_pages * (double)virtual_memory::page_size();
    state.counters["resident_gib"] = (resident_bytes - table_bytes) / (1 << 30);
#endif
    u64 live_bytes = 0;
    for (u32 i = 0; i < num_arrays; i++)
        live_bytes += sizes[size_indices[i]];
    double used_reservation_bytes = 0;
    if constexpr (has_arena<Resource>)
        used_reservation_bytes = (double)r.arena().bump_offset * 16;

    const auto free_start = clock::now();
    for (u32 i = 0; i < num_arrays; i++)
        check_and_free_array(i);
    const double free_ns = ns_since(free_start);

    state.counters["num_arrays"] = num_arrays;
    state.counters["fill_ns_per_array"] = fill_ns / num_arrays;
    state.counters["free_ns_per_array"] = free_ns / num_arrays;
    state.counters["max_batch_us"] = max_batch_ns / 1000;
    state.counters["live_gib_at_end"] = (double)live_bytes / (1 << 30);
    state.counters["used_reservation_gib"] = used_reservation_bytes / (1 << 30);
    state.SetItemsProcessed(state.iterations() * num_replacements_per_batch);
}

template<typename Resource>
void register_replacement_in_large_heap_cases(const std::string& name)
{
    std::vector<i64> live_gib = {1, 4, 8};
    if (const char* const s = std::getenv("FLOORMAT_LARGE_HEAP_RUN_16_AND_32_GIB"); s && *s)
        live_gib.insert(live_gib.end(), {16, 32});
    const auto add_args = [&](benchmark::Benchmark* b, u32 num_batches) {
        b->ArgNames({"live_gib", "seed"})->ArgsProduct({live_gib, {1, 2, 3, 4}})->Iterations(num_batches);
    };
    add_args(benchmark::RegisterBenchmark("Slab_ReplacementInLargeHeap/" + name + "/arrays:small",
                                          &Slab_ReplacementInLargeHeap<Resource, false>), 1 << 16);
    add_args(benchmark::RegisterBenchmark("Slab_ReplacementInLargeHeap/" + name + "/arrays:large",
                                          &Slab_ReplacementInLargeHeap<Resource, true>), 1 << 10);
}

template<typename Resource>
void register_grow_and_shrink_cases(const std::string& name)
{
    benchmark::RegisterBenchmark("Slab_GrowAndShrinkInTurns/" + name, &Slab_GrowAndShrinkInTurns<Resource>)
        ->ArgName("array_bytes")->Arg(64)->Arg(4096)->Arg(256 << 10)->Unit(benchmark::kMillisecond);
}

template<typename Resource>
void register_large_heap_cases(const std::string& name)
{
    constexpr u32 N = 16777216;
    const std::string suffix = "/" + name + "/n:" + std::to_string(N);
    register_replacement_cases_with_n<Resource, N>(name);
    benchmark::RegisterBenchmark("Slab_ShuffledDeallocate" + suffix, &Slab_ShuffledDeallocate<Resource, N>)
        ->Unit(benchmark::kMicrosecond)->UseManualTime();
    benchmark::RegisterBenchmark("Slab_AllocateThenDeallocate" + suffix, &Slab_AllocateThenDeallocate<Resource, N>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_PairsWithLiveBuffers" + suffix, &Slab_PairsWithLiveBuffers<Resource, N>);
}
#endif

[[maybe_unused]] const int registered = [] {
    using enum slab::thread_model;
    register_cases<new_delete_resource>("new_delete");
    register_cases<slab_resource<single_threaded>>("single_threaded");
    register_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_arrays_in_fragmented_heap_cases<new_delete_resource>("new_delete");
    register_arrays_in_fragmented_heap_cases<slab::memory_resource<void, with_decommit_delay_in_passes(
        with_decommit_policy(without_guard_pages(single_threaded), slab::decommit_policy::freed_byte_threshold), 1)>>(
        "single_threaded/decommit_policy:freed_byte_threshold/decommit_delay_in_passes:1");
    register_arrays_in_fragmented_heap_cases<slab::memory_resource<void, with_decommit_delay_in_passes(
        with_decommit_policy(without_guard_pages(multi_threaded), slab::decommit_policy::freed_byte_threshold), 1)>>(
        "multi_threaded/decommit_policy:freed_byte_threshold/decommit_delay_in_passes:1");
    register_contended_cases<new_delete_resource>("new_delete");
    register_contended_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_new_allocator_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_replacement_cases<new_delete_resource>("new_delete");
    register_replacement_cases<slab_resource<single_threaded>>("single_threaded");
    register_replacement_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_merge_cases<slab_resource<single_threaded>>("single_threaded");
    register_merge_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_cases_with_n<slab_resource_without_superpages<single_threaded>, 262144>(
        "single_threaded/superpages:off");
    register_cases_with_n<slab_resource_without_superpages<multi_threaded>, 262144>(
        "multi_threaded/superpages:off");
    register_merge_cases_with_n<slab_resource_without_superpages<single_threaded>, 262144>(
        "single_threaded/superpages:off");
    register_merge_cases_with_n<slab_resource_without_superpages<multi_threaded>, 262144>(
        "multi_threaded/superpages:off");
    register_read_cases_with_n<new_delete_resource, 2048>("new_delete");
    register_read_cases_with_n<new_delete_resource, 16384>("new_delete");
    register_read_cases_with_n<slab_resource_without_superpages<single_threaded>, 2048>(
        "single_threaded/superpages:off");
    register_read_cases_with_n<slab_resource_without_superpages<single_threaded>, 4096>(
        "single_threaded/superpages:off");
    register_read_cases_with_n<slab_resource_without_superpages<single_threaded>, 16384>(
        "single_threaded/superpages:off");
    register_read_cases_with_n<slab_resource_with_superpages_from_arena_base<single_threaded>, 2048>(
        "single_threaded/superpages:from_arena_base");
    register_read_cases_with_n<slab_resource_with_superpages_from_arena_base<single_threaded>, 4096>(
        "single_threaded/superpages:from_arena_base");
    register_read_cases_with_n<slab_resource_with_superpages_from_arena_base<single_threaded>, 16384>(
        "single_threaded/superpages:from_arena_base");
    register_read_cases_with_n<slab_resource_with_superpages_from_arena_base<single_threaded>, 262144>(
        "single_threaded/superpages:from_arena_base");
    benchmark::RegisterBenchmark("Slab_VectorPushBack/single_threaded_2_mib_slabs/n:100000",
                                 &Slab_VectorPushBack<slab_resource_with_2_mib_slabs, 100000>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_VectorPushBack/new_delete/n:8000",
                                 &Slab_VectorPushBack<new_delete_resource, 8000>)
        ->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Slab_VectorPushBack/single_threaded/n:8000",
                                 &Slab_VectorPushBack<slab_resource<slab::thread_model::single_threaded>, 8000>)
        ->Unit(benchmark::kMicrosecond);
    register_vector_push_back_cases<slab_resource_with_arrays_mapped_above_largest_slab<single_threaded>>(
        "single_threaded/arrays_above_largest_slab:mapped");
    register_vector_push_back_cases<slab_resource_with_arrays_mapped_above_largest_slab<multi_threaded>>(
        "multi_threaded/arrays_above_largest_slab:mapped");
    register_random_read_cases<new_delete_resource>("new_delete");
    register_random_read_cases<slab_resource<single_threaded>>("single_threaded");
    register_random_read_cases<slab_resource_with_superpages_from_arena_base<single_threaded>>(
        "single_threaded/superpages:from_arena_base");
    register_random_read_cases<slab_resource_without_superpages<single_threaded>>("single_threaded/superpages:off");
    register_random_array_replacement_cases<slab_resource_without_automatic_decommitting<single_threaded>>(
        "single_threaded/automatic_decommitting:off");
    register_random_array_replacement_cases<
        slab::memory_resource<void, with_freed_byte_decommit_threshold(1 << 20)>>(
        "single_threaded/freed_byte_decommit_threshold:1mib");
    register_random_array_replacement_cases<
        slab::memory_resource<void, with_committed_free_byte_watermarks(.25)>>(
        "single_threaded/committed_free_byte_high_watermark_fraction:0.25");
    register_random_array_replacement_cases<
        slab::memory_resource<void, with_committed_free_byte_watermarks(.5)>>(
        "single_threaded/committed_free_byte_high_watermark_fraction:0.5");
    constexpr slab::tunables default_tunables = without_guard_pages(single_threaded);
    register_random_array_replacement_cases<slab::memory_resource<
        void, with_decommit_policy(default_tunables, slab::decommit_policy::freed_byte_threshold)>>(
        "single_threaded/decommit_policy:freed_byte_threshold");
    if constexpr (default_tunables.decommit_delay_in_passes != 0)
        register_random_array_replacement_cases<
            slab::memory_resource<void, with_decommit_delay_in_passes(default_tunables, 0)>>(
            "single_threaded/decommit_delay_in_passes:0");
    register_random_array_replacement_cases<
        slab::memory_resource<void, with_decommit_delay_in_passes(default_tunables, 1)>>(
        "single_threaded/decommit_delay_in_passes:1");
    register_random_array_replacement_cases<
        slab::memory_resource<void, with_decommit_delay_in_passes(default_tunables, 4)>>(
        "single_threaded/decommit_delay_in_passes:4");
    register_random_array_replacement_cases<
        slab::memory_resource<void, with_decommit_delay_in_passes(default_tunables, 8)>>(
        "single_threaded/decommit_delay_in_passes:8");
    if constexpr (default_tunables.decommit_delay_in_passes != 16)
        register_random_array_replacement_cases<
            slab::memory_resource<void, with_decommit_delay_in_passes(default_tunables, 16)>>(
            "single_threaded/decommit_delay_in_passes:16");
    constexpr bool is_decommit_lazy_by_default = default_tunables.is_free_extent_decommitted_lazily;
    register_random_array_replacement_cases<slab::memory_resource<
        void, with_free_extent_decommitted_lazily(default_tunables, !is_decommit_lazy_by_default)>>(
        std::string{"single_threaded/free_extent_decommitted_lazily:"} + (is_decommit_lazy_by_default ? "off" : "on"));
    register_mixed_sizes_case_with_n<slab_resource_without_pool_per_type<single_threaded>, 4096>(
        "single_threaded/pool_per_type:off");
    register_mixed_sizes_case_with_n<slab_resource_without_pool_per_type<single_threaded>, 262144>(
        "single_threaded/pool_per_type:off");
    if constexpr (sizeof(void*) > 4)
        register_mixed_sizes_case_with_n<slab_resource_without_pool_per_type<single_threaded>, 4194304>(
            "single_threaded/pool_per_type:off");
#ifdef FM_SLAB_BENCH_LARGE_HEAP
    register_large_heap_cases<new_delete_resource>("new_delete");
    register_large_heap_cases<slab_resource<single_threaded>>("single_threaded");
    register_large_heap_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_replacement_in_large_heap_cases<new_delete_resource>("new_delete");
    register_replacement_in_large_heap_cases<slab_resource<single_threaded>>("single_threaded");
    register_replacement_in_large_heap_cases<slab_resource<multi_threaded>>("multi_threaded");
    register_grow_and_shrink_cases<new_delete_resource>("new_delete");
    register_grow_and_shrink_cases<slab_resource<single_threaded>>("single_threaded");
    register_grow_and_shrink_cases<slab_resource_with_free_superpages_kept_committed<single_threaded>>(
        "free_superpages_kept_committed");
    register_grow_and_shrink_cases<slab::memory_resource<void, with_free_extent_decommitted_lazily(
        without_guard_pages(single_threaded), false)>>("free_extents_decommitted_eagerly");
    constexpr u32 large_heap_n = 16777216;
    register_random_read_cases_with_n<new_delete_resource, large_heap_n>("new_delete");
    register_random_read_cases_with_n<slab_resource<single_threaded>, large_heap_n>("single_threaded");
    register_random_read_cases_with_n<slab_resource_with_superpages_from_arena_base<single_threaded>, large_heap_n>(
        "single_threaded/superpages:from_arena_base");
    register_random_read_cases_with_n<slab_resource_without_superpages<single_threaded>, large_heap_n>(
        "single_threaded/superpages:off");
    register_mixed_sizes_case_with_n<slab_resource_without_pool_per_type<single_threaded>, large_heap_n>(
        "single_threaded/pool_per_type:off");
#endif
    return 0;
}();

} // namespace

} // namespace floormat
