#include "editor/torture-test.hpp"
#include "src/world.hpp"
#include "compat/assert.hpp"
#include "compat/path.hpp"
#include <cr/Optional.h>
#include <cr/StringView.h>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

void World_Save(benchmark::State& state)
{
    constexpr auto tmp = "bench/world-save.tmp"_s, file = "bench/world-save.dat"_s;

    auto w = world();
    torture_test::generate_scene(w, -1, 14, true);

    const auto save = [&] {
        w.serialize(tmp);
        fm_assert(Path::move(tmp, file));
    };
    save(); // every timed iteration then replaces an existing file

    for (auto _ : state)
        save();

    const auto size = Path::size(file);
    fm_assert(size);
    state.counters["bytes"] = benchmark::Counter((double)*size, benchmark::Counter::kDefaults,
                                                 benchmark::Counter::kIs1024);
    fm_assert(Path::remove(file));
}
// fixed, because every call of this function generates the world again
BENCHMARK(World_Save)->Iterations(8)->Unit(benchmark::kMillisecond);

} // namespace

} // namespace floormat
