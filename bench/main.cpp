#include "loader/loader.hpp"
#include "compat/headless.hpp"
#include "compat/assert.hpp"
#include "src/hwy.hpp"
#include <cstdlib>
#include <cstring>
#include <hwy/targets.h>
#include <benchmark/benchmark.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace floormat {

namespace {

#define main bench_main
int bench_main(int argc, char** argv);
BENCHMARK_MAIN();
#undef main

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
