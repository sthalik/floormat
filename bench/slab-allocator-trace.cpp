#include "alloc-trace-recorder.hpp"
#include "alloc-trace-replay.hpp"
#include "compat/slab-allocator.inl"
#include "compat/assert.hpp"
#include "compat/atomic.hpp"
#include "compat/path.hpp"
#include "compat/borrowed-ptr.inl"
#include "compat/format.inl"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/critter.hpp"
#include "src/light.hpp"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/ground-atlas.hpp"
#include "src/wall-atlas.hpp"
#include "src/anim.hpp"
#include "src/tile-defs.hpp"
#include "loader/loader.hpp"
#include "loader/policy.hpp"
#include "loader/ground-cell.hpp"
#include "loader/wall-cell.hpp"
#include "loader/scenery-cell.hpp"
#include "serialize/json-helper.hpp"
#include "serialize/anim.hpp"
#include "serialize/json-wrapper.hpp"
#include <algorithm>
#include <barrier>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <cr/Algorithms.h>
#include <cr/Array.h>
#include <cr/GrowableArray.h>
#include <cr/Optional.h>
#include <cr/Pair.h>
#include <cr/ScopeGuard.h>
#include <cr/String.h>
#include <cr/StringView.h>
#include <cr/StructuredBindings.h>
#include <benchmark/benchmark.h>
#ifdef __linux__
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace floormat {

#ifdef __linux__
alloc_trace::trace_recorder alloc_trace::find_trace_recorder(benchmark::State& state, StringView workload)
{
    const char* const dir = std::getenv("FLOORMAT_ALLOC_TRACE_DIR");
    const auto start = reinterpret_cast<void (*)(const char*)>(dlsym(RTLD_DEFAULT, "fm_alloc_trace_start"));
    const auto stop = reinterpret_cast<void (*)()>(dlsym(RTLD_DEFAULT, "fm_alloc_trace_stop"));
    if (!dir || !*dir || !start || !stop)
    {
        state.SkipWithError("needs FLOORMAT_ALLOC_TRACE_DIR and LD_PRELOAD of the library that the "
                            "floormat-benchmark-alloc-trace-shim target builds");
        return {};
    }
    else
        return {start, stop, Path::join(StringView{dir}, workload + ".trace"_s)};
}
#endif

namespace {

using namespace floormat::alloc_trace;

Optional<replay_trace> read_replay_trace(StringView workload)
{
    const char* const dir = std::getenv("FLOORMAT_ALLOC_TRACE_DIR");
    if (!dir || !*dir)
        return {};
    const Optional<Array<char>> data = Path::read(Path::join(StringView{dir}, workload + ".trace"_s));
    if (!data || data->size() % sizeof(trace_record))
        return {};
    Array<trace_record> records{NoInit, data->size() / sizeof(trace_record)};
    Utility::copy(*data, arrayCast<char>(records));
    return convert_trace(records);
}

Optional<replay_trace> read_replayable_trace(benchmark::State& state, StringView workload)
{
    Optional<replay_trace> t = read_replay_trace(workload);
    if (!t)
        state.SkipWithError("no trace in FLOORMAT_ALLOC_TRACE_DIR");
    else if (!t->is_replayable)
    {
        state.SkipWithError("the trace has a record of a kind, size or alignment that the replayers don't support");
        t = NullOpt;
    }
    return t;
}

struct system_replayer
{
    void* allocate(const replay_event& e);
    void* reallocate(void* p, const replay_event& e);
    void deallocate(void* p, const replay_event& e) noexcept;
};

void* system_replayer::allocate(const replay_event& e)
{
    void* p = nullptr;
    switch (e.op)
    {
    case replay_op::new_object:
        p = e.align_log2 > 4 ? ::operator new(e.bytes, std::align_val_t{usize{1} << e.align_log2})
                             : ::operator new(e.bytes);
        break;
    case replay_op::calloc_bytes:
        return std::calloc(1, e.bytes);
    case replay_op::malloc_bytes:
        p = std::malloc(e.bytes);
        break;
    case replay_op::realloc_bytes:
    case replay_op::delete_object:
    case replay_op::free_bytes:
        fm_assert(false);
    }
    if (e.bytes)
        *static_cast<char*>(p) = (char)e.slot;
    return p;
}

void* system_replayer::reallocate(void* p, const replay_event& e)
{
    return std::realloc(p, e.bytes);
}

void system_replayer::deallocate(void* p, const replay_event& e) noexcept
{
    if (e.op == replay_op::free_bytes)
        std::free(p);
    else if (e.align_log2 > 4)
#ifdef __cpp_sized_deallocation
        ::operator delete(p, e.bytes, std::align_val_t{usize{1} << e.align_log2});
#else
        ::operator delete(p, std::align_val_t{usize{1} << e.align_log2});
#endif
    else
#ifdef __cpp_sized_deallocation
        ::operator delete(p, e.bytes);
#else
        ::operator delete(p);
#endif
}

template<typename Resource>
void* allocate_aligned_array(Resource& r, usize bytes, u8 align_log2)
{
    switch (align_log2)
    {
    case 5: return r.template allocate_array<32>(bytes);
    case 6: return r.template allocate_array<64>(bytes);
    case 7: return r.template allocate_array<128>(bytes);
    case 8: return r.template allocate_array<256>(bytes);
    case 9: return r.template allocate_array<512>(bytes);
    case 10: return r.template allocate_array<1024>(bytes);
    case 11: return r.template allocate_array<2048>(bytes);
    case 12: return r.template allocate_array<4096>(bytes);
    case 13: return r.template allocate_array<8192>(bytes);
    default:
        fm_assert(align_log2 == 4);
        return r.template allocate_array<16>(bytes);
    }
}

template<typename Resource>
void deallocate_aligned_array(Resource& r, void* p, usize bytes, u8 align_log2) noexcept
{
    switch (align_log2)
    {
    case 5: r.template deallocate_array<32>(p, bytes); break;
    case 6: r.template deallocate_array<64>(p, bytes); break;
    case 7: r.template deallocate_array<128>(p, bytes); break;
    case 8: r.template deallocate_array<256>(p, bytes); break;
    case 9: r.template deallocate_array<512>(p, bytes); break;
    case 10: r.template deallocate_array<1024>(p, bytes); break;
    case 11: r.template deallocate_array<2048>(p, bytes); break;
    case 12: r.template deallocate_array<4096>(p, bytes); break;
    case 13: r.template deallocate_array<8192>(p, bytes); break;
    default:
        fm_assert(align_log2 == 4);
        r.template deallocate_array<16>(p, bytes);
        break;
    }
}

template<typename Resource>
struct slab_replayer
{
    Resource r;

    void* allocate(const replay_event& e);
    void* reallocate(void* p, const replay_event& e);
    void deallocate(void* p, const replay_event& e) noexcept;
};

template<typename Resource>
void* slab_replayer<Resource>::allocate(const replay_event& e)
{
    void* const p = allocate_aligned_array(r, e.bytes, e.align_log2);
    if (e.op == replay_op::calloc_bytes)
        std::memset(p, 0, e.bytes);
    else if (e.bytes)
        *static_cast<char*>(p) = (char)e.slot;
    return p;
}

template<typename Resource>
void* slab_replayer<Resource>::reallocate(void* p, const replay_event& e)
{
    return r.template reallocate_array<16>(p, e.old_bytes, e.bytes);
}

template<typename Resource>
void slab_replayer<Resource>::deallocate(void* p, const replay_event& e) noexcept
{
    deallocate_aligned_array(r, p, e.bytes, e.align_log2);
}

// By default only calloc's buffers are filled, so a faster allocator saves a larger share of the time than it
// would in a program that fills its buffers.
bool is_buffer_written_every_64_bytes()
{
    static const bool value = [] {
        const char* const s = std::getenv("FLOORMAT_ALLOC_TRACE_WRITE_EVERY_64_BYTES");
        return s && *s;
    }();
    return value;
}

void write_every_64_bytes(void* p, usize from, usize to)
{
    for (usize i = from; i < to; i += 64)
        static_cast<volatile char*>(p)[i] = 1;
}

struct unshared_slots
{
    void* take_buffer(u32 slot);
    void put_buffer(u32 slot, void* p);

    void** slots;
};

void* unshared_slots::take_buffer(u32 slot) { return slots[slot]; }
void unshared_slots::put_buffer(u32 slot, void* p) { slots[slot] = p; }

struct wait_stats { u64 num_waits, num_ns_waited; };

struct shared_slots
{
    // Waits until another thread has put the buffer there.
    void* take_buffer(u32 slot);
    void put_buffer(u32 slot, void* p);
    template<typename F> void wait_until(F is_ready);

    void** slots;
    wait_stats& waits;
};

template<typename F>
[[fm_noinline]] void shared_slots::wait_until(F is_ready)
{
    using namespace std::chrono;
    constexpr u32 num_checks_before_yielding = 128;
    const auto from = steady_clock::now();
    for (u32 i = 0; !is_ready(); i++)
        if (i < num_checks_before_yielding)
            cpu_relax();
        else
            std::this_thread::yield();
    waits.num_waits++;
    waits.num_ns_waited += (u64)duration_cast<nanoseconds>(steady_clock::now() - from).count();
}

void* shared_slots::take_buffer(u32 slot)
{
    void*& s = slots[slot];
    void* p = atomic_load(&s, memory_order::acquire);
    if (!p) [[unlikely]]
    {
        wait_until([&s] { return atomic_load(&s, memory_order::acquire) != nullptr; });
        p = atomic_load(&s, memory_order::acquire);
    }
    atomic_store(&s, nullptr, memory_order::relaxed);
    return p;
}

void shared_slots::put_buffer(u32 slot, void* p)
{
    atomic_store(&slots[slot], p, memory_order::release);
}

template<typename Replayer, bool IsBufferWrittenEvery64Bytes, typename Slots>
void replay_events(Replayer& h, ArrayView<const replay_event> events, Slots slots)
{
    for (const replay_event& e : events)
        switch (e.op)
        {
        case replay_op::new_object:
        case replay_op::malloc_bytes:
        case replay_op::calloc_bytes: {
            void* const p = h.allocate(e);
            if constexpr (IsBufferWrittenEvery64Bytes)
                write_every_64_bytes(p, 0, e.bytes);
            slots.put_buffer(e.slot, p);
            break;
        }
        case replay_op::realloc_bytes: {
            void* const p = h.reallocate(slots.take_buffer(e.old_slot), e);
            if constexpr (IsBufferWrittenEvery64Bytes)
                write_every_64_bytes(p, e.old_bytes, e.bytes);
            slots.put_buffer(e.slot, p);
            break;
        }
        case replay_op::delete_object:
        case replay_op::free_bytes:
            h.deallocate(slots.take_buffer(e.slot), e);
            break;
        }
}

template<typename Replayer, typename Slots>
void replay_events(Replayer& h, ArrayView<const replay_event> events, Slots slots)
{
    if (is_buffer_written_every_64_bytes())
        replay_events<Replayer, true>(h, events, slots);
    else
        replay_events<Replayer, false>(h, events, slots);
}

struct alignas(64) replay_progress { u32 num_finished_epochs; };

template<typename Replayer>
void replay_events_of_thread(Replayer& h, const threaded_replay_trace& t, u32 thread, shared_slots slots,
                             ArrayView<replay_progress> progress)
{
    const replay_thread& x = t.threads[thread];
    u32 from = 0;
    for (u32 epoch = 0; epoch < x.epoch_ends.size(); epoch++)
    {
        if (epoch >= 2)
            for (const replay_progress& p : progress)
            {
                const auto is_ready = [&] {
                    return atomic_load(&p.num_finished_epochs, memory_order::acquire) >= epoch - 1;
                };
                if (!is_ready())
                    slots.wait_until(is_ready);
            }
        const u32 to = x.epoch_ends[epoch];
        replay_events(h, x.events.slice(from, to), slots);
        from = to;
        atomic_store(&progress[thread].num_finished_epochs, epoch + 1, memory_order::release);
    }
}

#ifdef __linux__
struct resident_bytes { double rss, rss_less_lazy_free; };

// LazyFree counts pages marked MADV_FREE and not written since, which Rss includes.
resident_bytes read_resident_bytes()
{
    const int fd = open("/proc/self/smaps_rollup", O_RDONLY | O_CLOEXEC);
    fm_assert(fd != -1);
    char buf[4096];
    usize len = 0;
    for (ssize_t n; len < sizeof buf - 1 && (n = read(fd, buf + len, sizeof buf - 1 - len)) > 0;)
        len += (usize)n;
    close(fd);
    buf[len] = '\0';
    const char* const rss = std::strstr(buf, "\nRss:");
    const char* const lazy_free = std::strstr(buf, "\nLazyFree:");
    unsigned long long rss_kib = 0, lazy_free_kib = 0;
    fm_assert(rss && lazy_free && std::sscanf(rss, "\nRss: %llu", &rss_kib) == 1 &&
              std::sscanf(lazy_free, "\nLazyFree: %llu", &lazy_free_kib) == 1);
    return {(double)rss_kib * 1024, (double)(rss_kib - lazy_free_kib) * 1024};
}
#endif

template<typename Replayer> constexpr bool is_slab_replayer = requires (const Replayer& h) { h.r.arena(); };

template<typename Replayer>
void Slab_ReplayTrace(benchmark::State& state, StringView workload)
{
    if (const Optional<replay_trace> t = read_replayable_trace(state, workload))
    {
        Array<void*> buffers{ValueInit, t->num_slots};
        const unshared_slots slots{buffers.data()};
#ifdef __linux__
        const resident_bytes before_replayer = read_resident_bytes();
#endif
        Replayer h;
        // Untimed, so the timed replays measure a heap in its steady state.
        replay_events(h, t->events, slots);
        u64 num_passes_before = 0, num_extents_decommitted_before = 0;
        if constexpr (is_slab_replayer<Replayer>)
        {
            num_passes_before = h.r.arena().num_automatic_decommit_passes;
            num_extents_decommitted_before = h.r.arena().num_extents_decommitted;
        }
        for (auto _ : state)
        {
            replay_events(h, t->events, slots);
            benchmark::ClobberMemory();
        }
        double num_passes = 0, num_extents_decommitted = 0;
        if constexpr (is_slab_replayer<Replayer>)
        {
            num_passes = (double)(h.r.arena().num_automatic_decommit_passes - num_passes_before);
            num_extents_decommitted =
                (double)(h.r.arena().num_extents_decommitted - num_extents_decommitted_before);
        }
        state.counters["automatic_decommit_passes"] =
            benchmark::Counter{num_passes, benchmark::Counter::kAvgIterations};
        state.counters["extents_decommitted"] = benchmark::Counter{num_extents_decommitted,
                                                                    benchmark::Counter::kAvgIterations};
#ifdef __linux__
        constexpr usize num_samples = 64;
        const usize num_events = t->events.size(), events_per_sample = (num_events + num_samples - 1) / num_samples;
        double rss_sum = 0, rss_peak = 0, rss_less_lazy_free_sum = 0, rss_less_lazy_free_peak = 0;
        usize num_samples_taken = 0;
        for (usize i = 0; i < num_events; i += events_per_sample)
        {
            replay_events(h, t->events.slice(i, std::min(num_events, i + events_per_sample)), slots);
            const resident_bytes b = read_resident_bytes();
            const double rss = b.rss - before_replayer.rss;
            const double rss_less_lazy_free = b.rss_less_lazy_free - before_replayer.rss_less_lazy_free;
            rss_sum += rss;
            rss_peak = std::max(rss_peak, rss);
            rss_less_lazy_free_sum += rss_less_lazy_free;
            rss_less_lazy_free_peak = std::max(rss_less_lazy_free_peak, rss_less_lazy_free);
            num_samples_taken++;
        }
        state.counters["mean_rss_mib"] = rss_sum / (double)num_samples_taken / (1 << 20);
        state.counters["peak_rss_mib"] = rss_peak / (1 << 20);
        state.counters["mean_rss_less_lazy_free_mib"] =
            rss_less_lazy_free_sum / (double)num_samples_taken / (1 << 20);
        state.counters["peak_rss_less_lazy_free_mib"] = rss_less_lazy_free_peak / (1 << 20);
#endif
        if (is_buffer_written_every_64_bytes())
            state.SetLabel("buffers written every 64 bytes");
        state.SetItemsProcessed(state.iterations() * (i64)t->events.size());
        state.counters["events"] = (double)t->events.size();
        state.counters["allocations"] = t->num_allocations;
        state.counters["reallocations"] = t->num_reallocations;
        state.counters["max_live_kib"] = (double)t->max_live_bytes / 1024;
        state.counters["unmatched_frees"] = t->num_unmatched_frees;
        state.counters["freed_at_end"] = t->num_freed_at_end;
    }
}

struct alignas(64) replay_times
{
    wait_stats waits;
    u64 num_ns_busy;
};

// The time reported is the sum over the threads of the time they spent outside waits for each other. A thread runs
// without competition while the others wait, so what sharing costs or saves is understated.
template<typename Replayer>
void Slab_ReplayTraceWithThreads(benchmark::State& state, StringView workload)
{
    const Optional<replay_trace> recorded = read_replayable_trace(state, workload);
    if (recorded && recorded->num_recorded_threads == 1)
        state.SkipWithMessage("the trace doesn't tell threads apart");
    else if (recorded)
    {
        struct alignas(64) cache_line { void* slots[8]; };

        const u32 num_threads = (u32)state.range(0);
        const threaded_replay_trace t = divide_among_threads(*recorded, num_threads);
        Array<cache_line> cache_lines{ValueInit, t.num_slots / array_size(cache_line{}.slots)};
        Array<replay_progress> progress{ValueInit, num_threads};
        Array<replay_times> times{ValueInit, num_threads};
        Replayer h;
        bool is_finished = false;
        std::barrier barrier{(std::ptrdiff_t)num_threads};

        const auto replay_share_of_thread = [&](u32 thread) {
            using namespace std::chrono;
            wait_stats waits{};
            const auto from = steady_clock::now();
            replay_events_of_thread(h, t, thread, {reinterpret_cast<void**>(cache_lines.data()), waits}, progress);
            const u64 num_ns = (u64)duration_cast<nanoseconds>(steady_clock::now() - from).count();
            times[thread] = {waits, num_ns - waits.num_ns_waited};
        };
        const auto replay_on_all_threads = [&] {
            for (replay_progress& p : progress)
                p.num_finished_epochs = 0;
            barrier.arrive_and_wait();
            replay_share_of_thread(0);
            barrier.arrive_and_wait();
        };

        Array<std::thread> threads{ValueInit, num_threads - 1};
        for (u32 i = 0; i < threads.size(); i++)
            threads[i] = std::thread{[&, i] {
                for (;;)
                {
                    barrier.arrive_and_wait();
                    if (is_finished)
                        break;
                    replay_share_of_thread(i + 1);
                    barrier.arrive_and_wait();
                }
            }};
        // Untimed, so the timed replays measure a heap in its steady state.
        replay_on_all_threads();
        replay_times sum{};
        for (auto _ : state)
        {
            replay_on_all_threads();
            u64 num_ns_busy = 0;
            for (const replay_times& x : times)
            {
                num_ns_busy += x.num_ns_busy;
                sum.waits.num_waits += x.waits.num_waits;
                sum.waits.num_ns_waited += x.waits.num_ns_waited;
            }
            sum.num_ns_busy += num_ns_busy;
            state.SetIterationTime((double)num_ns_busy * 1e-9);
        }
        is_finished = true;
        barrier.arrive_and_wait();
        for (std::thread& x : threads)
            x.join();
        for (const cache_line& line : cache_lines)
            for (const void* p : line.slots)
                fm_assert(!p);

        if (is_buffer_written_every_64_bytes())
            state.SetLabel("buffers written every 64 bytes");
        state.SetItemsProcessed(state.iterations() * (i64)recorded->events.size());
        state.counters["events"] = (double)recorded->events.size();
        state.counters["recorded_threads"] = recorded->num_recorded_threads;
        state.counters["frees"] = t.num_frees;
        state.counters["cross_thread_frees"] = t.num_cross_thread_frees;
        state.counters["recorded_cross_thread_frees"] = t.num_recorded_cross_thread_frees;
        state.counters["waits"] = benchmark::Counter{(double)sum.waits.num_waits, benchmark::Counter::kAvgIterations};
        state.counters["waiting_time_fraction"] =
            (double)sum.waits.num_ns_waited / (double)(sum.waits.num_ns_waited + sum.num_ns_busy);
    }
}

constexpr slab::tunables trace_tunables(slab::thread_model thread_model, slab::decommit_policy decommit_policy,
                                        usize freed_byte_decommit_threshold,
                                        bool is_free_extent_decommitted_lazily)
{
    slab::tunables tunables = {.thread_model = thread_model, .buffer_source = slab::buffer_source::slabs};
    tunables.decommit_policy = decommit_policy;
    tunables.freed_byte_decommit_threshold = freed_byte_decommit_threshold;
    tunables.is_free_extent_decommitted_lazily = is_free_extent_decommitted_lazily;
    return tunables;
}

template<slab::thread_model ThreadModel,
         usize FreedByteDecommitThreshold = slab::tunables{}.freed_byte_decommit_threshold,
         bool IsFreeExtentDecommittedLazily = slab::tunables{}.is_free_extent_decommitted_lazily>
using trace_resource = slab::memory_resource<
    void, trace_tunables(ThreadModel, slab::tunables{}.decommit_policy, FreedByteDecommitThreshold,
                              IsFreeExtentDecommittedLazily)>;

template<slab::thread_model ThreadModel, slab::decommit_policy DecommitPolicy>
using trace_resource_with_decommit_policy = slab::memory_resource<
    void, trace_tunables(ThreadModel, DecommitPolicy, slab::tunables{}.freed_byte_decommit_threshold,
                              slab::tunables{}.is_free_extent_decommitted_lazily)>;

consteval slab::tunables trace_tunables_with_watermarks(double high_watermark_fraction)
{
    slab::tunables tunables = trace_tunables(slab::thread_model::single_threaded,
                                             slab::decommit_policy::committed_free_byte_watermarks,
                                             slab::tunables{}.freed_byte_decommit_threshold,
                                             slab::tunables{}.is_free_extent_decommitted_lazily);
    tunables.committed_free_byte_high_watermark_fraction = high_watermark_fraction;
    tunables.committed_free_byte_low_watermark_fraction = high_watermark_fraction / 2;
    return tunables;
}

template<double HighWatermarkFraction>
using trace_resource_with_watermarks =
    slab::memory_resource<void, trace_tunables_with_watermarks(HighWatermarkFraction)>;

constexpr slab::tunables with_decommit_delay_in_passes(slab::tunables tunables, u8 decommit_delay_in_passes)
{
    tunables.decommit_delay_in_passes = decommit_delay_in_passes;
    return tunables;
}

template<slab::tunables Tunables>
void register_replay_trace_case(const std::string& name, StringView workload)
{
    benchmark::RegisterBenchmark(name, &Slab_ReplayTrace<slab_replayer<slab::memory_resource<void, Tunables>>>,
                                 workload)
        ->Unit(benchmark::kMicrosecond);
}

#ifdef __linux__
void make_generated_world(world& w, i16 side)
{
    const auto& tiles = loader.ground_atlas("tiles");
    const auto& wall = loader.wall_atlas("empty", loader_policy::warn);
    const scenery_proto& table = loader.scenery("table1");
    const scenery_proto& door = loader.scenery("door1");
    const scenery_proto& control_panel = loader.scenery("control panel (wall) 1");
    u32 num_critters = 0;
    for (i16 y = 0; y < side; y++)
        for (i16 x = 0; x < side; x++)
        {
            const auto ch = chunk_coords_{x, y, 0};
            chunk& c = w[ch];
            c.mark_modified();
            for (u32 j = 0; j < TILE_MAX_DIM; j++)
                for (u32 i = 0; i < TILE_MAX_DIM; i++)
                {
                    c.set_ground({i, j}, {tiles, variant_t((j * TILE_MAX_DIM + i) % tiles->num_tiles())});
                    if (j % 4 == 0 && i % 3 != 0)
                        c.set_wall_north({i, j}, {wall, 0});
                    if (i % 5 == 0 && j % 2 == 1)
                        c.set_wall_west({i, j}, {wall, 0});
                    const auto pos = global_coords{ch, {i, j}};
                    switch ((i * 7 + j * 13 + (u32)x * 3 + (u32)y * 5) % 16)
                    {
                    case 0:
                        w.make_scenery(w.make_id(), pos, scenery_proto(table));
                        break;
                    case 5:
                        w.make_scenery(w.make_id(), pos, scenery_proto(door));
                        break;
                    case 9:
                        w.make_scenery(w.make_id(), pos, scenery_proto(control_panel));
                        break;
                    case 11: {
                        auto L = light_proto{};
                        L.color = {64, 128, 252, 201};
                        L.max_distance = float{0.125};
                        L.falloff = light_falloff::quadratic;
                        w.make_object<light>(w.make_id(), pos, L);
                        break;
                    }
                    case 14: {
                        char buf[32];
                        const auto len = snformat(buf, "npc {}", num_critters++);
                        critter_proto cproto;
                        cproto.name = StringView{buf, len};
                        w.make_object<critter>(w.make_id(), pos, cproto);
                        break;
                    }
                    default:
                        break;
                    }
                }
        }
}

auto make_world_load_workload(String path)
{
    (void)world::deserialize(path, loader_policy::warn);
    return [path = std::move(path)] {
        auto w = world::deserialize(path, loader_policy::warn);
        benchmark::DoNotOptimize(&w);
    };
}

auto make_world_save_workload(const String& from, String to)
{
    auto w = world::deserialize(from, loader_policy::warn);
    w.serialize(to);
    return [w = std::move(w), to = std::move(to)]() mutable { w.serialize(to); };
}

auto make_world_create_workload()
{
    auto run_workload = [] {
        auto w = world();
        make_generated_world(w, 16);
        benchmark::DoNotOptimize(&w);
    };
    run_workload();
    return run_workload;
}

void make_generated_save(const String& filename)
{
    auto w = world();
    make_generated_world(w, 16);
    w.serialize(filename);
}

Array<String> json_paths_in(StringView dir, StringView excluded_name)
{
    const auto names = Path::list(dir, Path::ListFlag::SkipDirectories | Path::ListFlag::SkipDotAndDotDot |
                                           Path::ListFlag::SortAscending);
    fm_assert(names);
    Array<String> paths;
    arrayReserve(paths, names->size());
    for (const String& name : *names)
        if (name.hasSuffix(".json"_s) && name != excluded_name)
            arrayAppend(paths, Path::join(dir, name));
    return paths;
}

auto make_json_atlas_defs_workload()
{
    Array<String> anim_paths = json_paths_in(loader.ANIM_PATH, {});
    for (String& path : json_paths_in(loader.SCENERY_PATH, "scenery.json"_s))
        arrayAppend(anim_paths, std::move(path));
    for (String& path : json_paths_in(Path::join(loader.SCENERY_PATH, "furniture"_s), {}))
        arrayAppend(anim_paths, std::move(path));
    Array<String> wall_paths = json_paths_in(loader.WALL_TILESET_PATH, "walls.json"_s);
    auto run_workload = [anim_paths = std::move(anim_paths), wall_paths = std::move(wall_paths)] {
        for (const String& path : anim_paths)
        {
            auto def = json_helper::from_json<anim_def>(path);
            benchmark::DoNotOptimize(&def);
        }
        for (const String& path : wall_paths)
        {
            auto def = wall_atlas_def::deserialize(path);
            benchmark::DoNotOptimize(&def);
        }
        auto ground = ground_cell::load_atlases_from_json();
        auto walls = wall_cell::load_atlases_from_json();
        auto sceneries = scenery_cell::load_atlases_from_json();
        benchmark::DoNotOptimize(&ground);
        benchmark::DoNotOptimize(&walls);
        benchmark::DoNotOptimize(&sceneries);
    };
    run_workload();
    return run_workload;
}

template<typename MakeWorkload>
void Slab_RecordTrace(benchmark::State& state, const char* workload, MakeWorkload make_workload)
{
    if (const trace_recorder r = find_trace_recorder(state, workload); r.start)
    {
        const auto [filename, _] = Path::createTemporaryFile("slab-trace"_s, ".dat"_s);
        fm_assert(filename);
        auto run_workload = make_workload(filename);
        for (auto _ : state)
        {
            r.start(r.path.data());
            run_workload();
            r.stop();
        }
    }
}

template<typename MakeWorkload>
void register_record_case(const char* workload, MakeWorkload make_workload)
{
    benchmark::RegisterBenchmark(std::string{"Slab_RecordTrace/"} + workload,
                                 [=](benchmark::State& state) { Slab_RecordTrace(state, workload, make_workload); })
        ->Iterations(1)->Unit(benchmark::kMillisecond);
}
#endif

[[maybe_unused]] const int registered = [] {
    // Without a trace directory every case would only report an error.
    const char* const dir = std::getenv("FLOORMAT_ALLOC_TRACE_DIR");
    if (!dir || !*dir)
        return 0;
#ifdef __linux__
    register_record_case("world_load_proto_31", [](const String&) {
        return make_world_load_workload("bench/save/proto-31-quicksave.dat"_s);
    });
    register_record_case("world_load_proto_32", [](const String&) {
        return make_world_load_workload("bench/save/proto-32-quicksave.dat"_s);
    });
    register_record_case("world_load_proto_32_copy_4", [](const String&) {
        return make_world_load_workload("bench/save/proto-32-quicksave-copy-4.dat"_s);
    });
    register_record_case("world_load_generated", [](const String& filename) {
        make_generated_save(filename);
        return make_world_load_workload(filename);
    });
    register_record_case("world_save_proto_32", [](const String& filename) {
        return make_world_save_workload("bench/save/proto-32-quicksave.dat"_s, filename);
    });
    register_record_case("world_save_proto_32_copy_4", [](const String& filename) {
        return make_world_save_workload("bench/save/proto-32-quicksave-copy-4.dat"_s, filename);
    });
    register_record_case("world_save_generated", [](const String& filename) {
        make_generated_save(filename);
        return make_world_save_workload(filename, filename);
    });
    register_record_case("world_create_generated", [](const String&) { return make_world_create_workload(); });
    if constexpr (decltype(json_memory_resource)::tunables.buffer_source == slab::buffer_source::slabs)
        benchmark::RegisterBenchmark("Slab_RecordTrace/json_atlas_defs", [](benchmark::State& state) {
            state.SkipWithError("needs a build that defines fm_ALLOC_TRACE_SHIM=1, since the shim doesn't see "
                                "the slab buffers that nlohmann_json gets from json_memory_resource");
        })->Iterations(1);
    else
        register_record_case("json_atlas_defs", [](const String&) { return make_json_atlas_defs_workload(); });
#endif
    using enum slab::thread_model;
    // Static, since the registered cases keep views of these names.
    static const auto names = Path::list(StringView{dir}, Path::ListFlag::SkipDirectories |
                                                              Path::ListFlag::SkipDotAndDotDot |
                                                              Path::ListFlag::SortAscending);
    for (const String& name : names ? arrayView(*names) : nullptr)
    {
        if (!name.hasSuffix(".trace"_s))
            continue;
        const StringView workload = name.exceptSuffix(".trace"_s);
        const std::string suffix = "/" + std::string{workload.data(), workload.size()};
        benchmark::RegisterBenchmark("Slab_ReplayTrace/system" + suffix, &Slab_ReplayTrace<system_replayer>, workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTrace/single_threaded" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource<single_threaded>>>, workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTrace/multi_threaded" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource<multi_threaded>>>,
                                     workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTraceWithThreads/system" + suffix,
                                     &Slab_ReplayTraceWithThreads<system_replayer>, workload)
            ->ArgName("replay_threads")->RangeMultiplier(2)->Range(2, 8)
            ->UseManualTime()->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTraceWithThreads/multi_threaded" + suffix,
                                     &Slab_ReplayTraceWithThreads<slab_replayer<trace_resource<multi_threaded>>>,
                                     workload)
            ->ArgName("replay_threads")->RangeMultiplier(2)->Range(2, 8)
            ->UseManualTime()->Unit(benchmark::kMicrosecond);
        constexpr auto none = slab::decommit_policy::none;
        benchmark::RegisterBenchmark(
            "Slab_ReplayTrace/single_threaded/automatic_decommitting:off" + suffix,
            &Slab_ReplayTrace<slab_replayer<trace_resource_with_decommit_policy<single_threaded, none>>>, workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTrace/single_threaded/freed_byte_decommit_threshold:8mib" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource<single_threaded, 8 << 20>>>,
                                     workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTrace/single_threaded/freed_byte_decommit_threshold:1mib" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource<single_threaded, 1 << 20>>>,
                                     workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark("Slab_ReplayTrace/single_threaded/freed_byte_decommit_threshold:0" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource<single_threaded, 0>>>,
                                     workload)
            ->Unit(benchmark::kMicrosecond);
        constexpr usize default_threshold = slab::tunables{}.freed_byte_decommit_threshold;
        constexpr bool is_decommit_lazy_by_default = slab::tunables{}.is_free_extent_decommitted_lazily;
        benchmark::RegisterBenchmark(
            std::string{"Slab_ReplayTrace/single_threaded/free_extent_decommitted_lazily:"}
            + (is_decommit_lazy_by_default ? "off" : "on") + suffix,
            &Slab_ReplayTrace<slab_replayer<
                trace_resource<single_threaded, default_threshold, !is_decommit_lazy_by_default>>>,
            workload)
            ->Unit(benchmark::kMicrosecond);
        const std::string watermarks = "Slab_ReplayTrace/single_threaded/committed_free_byte_high_watermark_fraction:";
        benchmark::RegisterBenchmark(watermarks + "0.25" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource_with_watermarks<.25>>>, workload)
            ->Unit(benchmark::kMicrosecond);
        benchmark::RegisterBenchmark(watermarks + "0.5" + suffix,
                                     &Slab_ReplayTrace<slab_replayer<trace_resource_with_watermarks<.5>>>, workload)
            ->Unit(benchmark::kMicrosecond);
        constexpr auto freed_byte_threshold = slab::decommit_policy::freed_byte_threshold;
        benchmark::RegisterBenchmark(
            "Slab_ReplayTrace/single_threaded/decommit_policy:freed_byte_threshold" + suffix,
            &Slab_ReplayTrace<slab_replayer<
                trace_resource_with_decommit_policy<single_threaded, freed_byte_threshold>>>,
            workload)
            ->Unit(benchmark::kMicrosecond);
        constexpr slab::tunables default_tunables = trace_tunables(
            single_threaded, slab::tunables{}.decommit_policy, default_threshold, is_decommit_lazy_by_default);
        if constexpr (default_tunables.decommit_delay_in_passes != 0)
            register_replay_trace_case<with_decommit_delay_in_passes(default_tunables, 0)>(
                "Slab_ReplayTrace/single_threaded/decommit_delay_in_passes:0" + suffix, workload);
        register_replay_trace_case<with_decommit_delay_in_passes(default_tunables, 1)>(
            "Slab_ReplayTrace/single_threaded/decommit_delay_in_passes:1" + suffix, workload);
        register_replay_trace_case<with_decommit_delay_in_passes(default_tunables, 4)>(
            "Slab_ReplayTrace/single_threaded/decommit_delay_in_passes:4" + suffix, workload);
        register_replay_trace_case<with_decommit_delay_in_passes(default_tunables, 8)>(
            "Slab_ReplayTrace/single_threaded/decommit_delay_in_passes:8" + suffix, workload);
        if constexpr (default_tunables.decommit_delay_in_passes != 16)
            register_replay_trace_case<with_decommit_delay_in_passes(default_tunables, 16)>(
                "Slab_ReplayTrace/single_threaded/decommit_delay_in_passes:16" + suffix, workload);
    }
    return 0;
}();

} // namespace

} // namespace floormat
