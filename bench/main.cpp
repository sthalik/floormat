#include "loader/loader.hpp"
#include "compat/headless.hpp"
#include "compat/assert.hpp"
#include "src/hwy.hpp"
#include <cstdlib>
#include <cstring>
#include <memory>
#include <hwy/targets.h>
#include <benchmark/benchmark.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#elif defined __linux__
#include "compat/virtual-memory.hpp"
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#endif

#if defined _WIN32 || defined __linux__
// Google Benchmark defines these flags without declaring them in its public headers.
namespace benchmark {
BENCHMARK_EXPORT extern std::string FLAGS_benchmark_out, FLAGS_benchmark_out_format;
BENCHMARK_EXPORT extern bool FLAGS_benchmark_counters_tabular;
} // namespace benchmark
#endif

namespace floormat {

namespace {

#if defined _WIN32 || defined __linux__

#ifdef _WIN32
constexpr auto resident_memory_counter_name = "working_set";
#else
constexpr auto resident_memory_counter_name = "rss";
#endif

double resident_memory_bytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters = {};
    fm_assert(GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters));
    return (double)counters.WorkingSetSize;
#else
    const int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
    fm_assert(fd != -1);
    char buf[128];
    const auto len = read(fd, buf, sizeof buf - 1);
    close(fd);
    fm_assert(len > 0);
    buf[len] = '\0';
    unsigned long long size = 0, resident = 0;
    fm_assert(sscanf(buf, "%llu %llu", &size, &resident) == 2);
    return (double)resident * (double)virtual_memory::page_size();
#endif
}

// Adds the process's working set or RSS when each benchmark's runs are reported.
// That includes memory still held from earlier benchmarks.
struct resident_memory_reporter final : benchmark::BenchmarkReporter
{
    explicit resident_memory_reporter(std::unique_ptr<BenchmarkReporter> reporter);

    bool ReportContext(const Context& context) override;
    void ReportRunsConfig(double min_time, bool has_explicit_iters, benchmark::IterationCount iters) override;
    void ReportRuns(const std::vector<Run>& runs) override;
    void Finalize() override;
    void List(const std::vector<benchmark::internal::BenchmarkInstance>& benchmarks) override;

    std::unique_ptr<BenchmarkReporter> reporter;
};

resident_memory_reporter::resident_memory_reporter(std::unique_ptr<BenchmarkReporter> reporter) :
    reporter{std::move(reporter)}
{
}

bool resident_memory_reporter::ReportContext(const Context& context)
{
    // SetOutputStream() isn't virtual, so reporter gets the streams RunSpecifiedBenchmarks() gave this one.
    reporter->SetOutputStream(&GetOutputStream());
    reporter->SetErrorStream(&GetErrorStream());
    return reporter->ReportContext(context);
}

void resident_memory_reporter::ReportRunsConfig(double min_time, bool has_explicit_iters,
                                                benchmark::IterationCount iters)
{
    reporter->ReportRunsConfig(min_time, has_explicit_iters, iters);
}

void resident_memory_reporter::ReportRuns(const std::vector<Run>& runs)
{
    const double bytes = resident_memory_bytes();
    auto runs_with_counter = runs;
    for (auto& run : runs_with_counter)
        if (run.run_type == Run::RT_Iteration)
            run.counters[resident_memory_counter_name] = {bytes, benchmark::Counter::kDefaults,
                                                          benchmark::Counter::kIs1024};
    reporter->ReportRuns(runs_with_counter);
}

void resident_memory_reporter::Finalize()
{
    reporter->Finalize();
}

void resident_memory_reporter::List(const std::vector<benchmark::internal::BenchmarkInstance>& benchmarks)
{
    reporter->List(benchmarks);
}

void run_benchmarks()
{
    auto display_reporter = resident_memory_reporter{benchmark::CreateDefaultDisplayReporter()};
    // For other formats, Google Benchmark creates its own file reporter, without the counter.
    std::unique_ptr<resident_memory_reporter> file_reporter;
    if (const auto& format = benchmark::FLAGS_benchmark_out_format; !benchmark::FLAGS_benchmark_out.empty())
    {
        if (format == "json")
            file_reporter = std::make_unique<resident_memory_reporter>(
                std::make_unique<benchmark::JSONReporter>());
        else if (format == "console")
        {
            using benchmark::ConsoleReporter;
            const auto options = benchmark::FLAGS_benchmark_counters_tabular ? ConsoleReporter::OO_Tabular
                                                                             : ConsoleReporter::OO_None;
            file_reporter = std::make_unique<resident_memory_reporter>(std::make_unique<ConsoleReporter>(options));
        }
    }
    benchmark::RunSpecifiedBenchmarks(&display_reporter, file_reporter.get());
}

#else

void run_benchmarks()
{
    benchmark::RunSpecifiedBenchmarks();
}

#endif

int bench_main(int argc, char** argv)
{
    benchmark::MaybeReenterWithoutASLR(argc, argv);
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv))
        return 1;
    run_benchmarks();
    benchmark::Shutdown();
    return 0;
}

struct bench_app final : private FM_APPLICATION
{
    using Application = FM_APPLICATION;
    explicit bench_app(int argc, char** argv);

    int exec() override;
    ~bench_app();

    int argc;
    char** argv;
};
bench_app::~bench_app() { loader.destroy(); }

int argc_ = 0; // NOLINT

bench_app::bench_app(int argc, char** argv) :
    Application {
        {argc_, nullptr},
        Configuration{}.setFlags(Configuration::Flag::QuietLog)
    },
    argc{argc}, argv{argv}
{
}

int bench_app::exec()
{
    if (const auto* s = getenv("FLOORMAT_HWY_TARGET"); s && *s)
    {
        i64 t = 0;
        if (!strcmp(s, "avx3_zen4"))
            t = HWY_AVX3_ZEN4;
        else if (!strcmp(s, "avx3"))
            t = HWY_AVX3;
        else if (!strcmp(s, "avx2"))
            t = HWY_AVX2;
        else if (!strcmp(s, "sse4"))
            t = HWY_SSE4;
        else
            fm_abort("FLOORMAT_HWY_TARGET must be avx3_zen4, avx3, avx2 or sse4");
        const i64 supported =hwy::SupportedTargets() & ~(t - 1);
        if (!(supported & t))
            fm_abort("this CPU lacks FLOORMAT_HWY_TARGET=%s", s);
        hwy::SetSupportedTargetsForTest(supported);
        vqsort_refresh_targets();
    }
#ifdef __GLIBC__
    // glibc raises its mmap threshold after freeing an mmapped chunk, which carries over between benchmark cases.
    // Pinned at DEFAULT_MMAP_THRESHOLD_MAX, the most allocations come from the heap.
    constexpr int mmap_threshold = sizeof(long) == 8 ? (int)(4 * 1024 * 1024 * sizeof(long)) : 512 * 1024;
    fm_assert(mallopt(M_MMAP_THRESHOLD, mmap_threshold) && mallopt(M_TRIM_THRESHOLD, 2 * mmap_threshold));
#endif
    // Lower bits are preferred targets, so dispatch picks the lowest one compiled and supported.
    const auto avail = hwy::SupportedTargets() & HWY_TARGETS;
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wused-but-marked-unused"
#endif
    benchmark::AddCustomContext("hwy_target", hwy::TargetName(avail & -avail));
#ifdef __GLIBC__
    benchmark::AddCustomContext("glibc_mmap_threshold", std::to_string(mmap_threshold));
#endif
#ifdef __clang__
#pragma clang diagnostic pop
#endif
    return bench_main(argc, argv);
}

} // namespace

} // namespace floormat

using namespace floormat;

int main(int argc, char** argv)
{
    loader_::maybe_init_system();
    int status;
    {   auto app = bench_app{argc, argv};
        status = app.exec();
    }
    return status;
}
