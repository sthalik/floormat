#include "serialize/anim.hpp"
#include "compat/assert.hpp"
#include "compat/path.hpp"
#include <cr/Array.h>
#include <cr/Optional.h>
#include <cr/StringView.h>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

constexpr auto anim_def_path = "art/anim/npc-walk.sexp"_s;

void Anim_Def_Read_File(benchmark::State& state)
{
    for (auto _ : state)
    {
        auto def = lisp_helper::from_lisp<anim_def>(anim_def_path);
        benchmark::DoNotOptimize(def);
    }
}

void Anim_Def_Read_Text(benchmark::State& state)
{
    const auto text = Path::read(anim_def_path);
    fm_assert(text);
    for (auto _ : state)
    {
        auto def = lisp_helper::from_lisp<anim_def>(lisp_file{anim_def_path, *text});
        benchmark::DoNotOptimize(def);
    }
    state.SetBytesProcessed((i64)state.iterations() * (i64)text->size());
}

void Anim_Def_Write_Text(benchmark::State& state)
{
    const auto def = lisp_helper::from_lisp<anim_def>(anim_def_path);
    usize size = 0;
    for (auto _ : state)
    {
        lisp::writer writer;
        write_value(writer, def);
        auto text = writer.text();
        size = text.size();
        benchmark::DoNotOptimize(text);
    }
    state.SetBytesProcessed((i64)state.iterations() * (i64)size);
}

BENCHMARK(Anim_Def_Read_File)->Unit(benchmark::kMicrosecond);
BENCHMARK(Anim_Def_Read_Text)->Unit(benchmark::kMicrosecond);
BENCHMARK(Anim_Def_Write_Text)->Unit(benchmark::kMicrosecond);

} // namespace

} // namespace floormat
