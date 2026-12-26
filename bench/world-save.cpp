#include "editor/torture-test.hpp"
#include "src/world.hpp"
#include "compat/assert.hpp"
#include "compat/path.hpp"
#include <cr/Optional.h>
#include <cr/Pair.h>
#include <cr/ScopeGuard.h>
#include <cr/String.h>
#include <cr/StructuredBindings.h>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

void World_Save(benchmark::State& state)
{
    const auto [filename, _] = Path::createTemporaryFile("world-save"_s, ".dat"_s);
    fm_assert(filename);
    const auto tmp = filename + ".tmp"_s;

    auto w = world();
    torture_test::generate_scene(w, -1, 14, true);

    const auto save = [&] {
        w.serialize(tmp);
        fm_assert(Path::move(tmp, filename));
    };
    save(); // every timed iteration then replaces an existing file

    for (auto _ : state)
        save();

    const auto size = Path::size(filename);
    fm_assert(size);
    state.counters["bytes"] = benchmark::Counter((double)*size, benchmark::Counter::kDefaults,
                                                 benchmark::Counter::kIs1024);
}
// fixed, because every call of this function generates the world again
BENCHMARK(World_Save)->Iterations(8)->Unit(benchmark::kMillisecond);

} // namespace

} // namespace floormat
