#include "serialize/json-helper.hpp"
#include "serialize/anim.hpp"
#include "compat/assert.hpp"
#include <string>
#include <cr/Array.h>
#include <cr/Optional.h>
#include <cr/Path.h>
#include <cr/StringView.h>
#include <nlohmann/json.hpp>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

constexpr struct {
    const char* name;
    StringView path;
} anim_def_files[] = {
    { "npc-walk", "art/anim/npc-walk.json"_s },
    { "door-close", "art/scenery/door-close.json"_s },
};

Array<char> read_file(StringView path)
{
    auto data = Path::read(path);
    fm_assert(data);
    return std::move(*data);
}

anim_def parse_anim_def(ArrayView<const char> text)
{
    return nlohmann_json::parse(text.begin(), text.end()).get<anim_def>();
}

void Json_Anim_Def_Nlohmann_Read_File(benchmark::State& state, StringView path)
{
    for (auto _ : state)
    {
        anim_def def = json_helper::from_json<anim_def>(path);
        benchmark::DoNotOptimize(def);
    }
}

void Json_Anim_Def_Nlohmann_Read_Text(benchmark::State& state, StringView path)
{
    const Array<char> text = read_file(path);
    fm_assert(nlohmann_json(parse_anim_def(text)).dump() ==
              nlohmann_json(json_helper::from_json<anim_def>(path)).dump());
    for (auto _ : state)
    {
        anim_def def = parse_anim_def(text);
        benchmark::DoNotOptimize(def);
    }
}

void Json_Anim_Def_Nlohmann_Write(benchmark::State& state, StringView path)
{
    const anim_def def = json_helper::from_json<anim_def>(path);
    for (auto _ : state)
    {
        auto text = nlohmann_json(def).dump(2, ' ');
        benchmark::DoNotOptimize(text);
    }
}

constexpr struct {
    const char* name;
    void(*function)(benchmark::State&, StringView);
} anim_def_benchmarks[] = {
    { "Json_Anim_Def_Nlohmann_Read_File", Json_Anim_Def_Nlohmann_Read_File },
    { "Json_Anim_Def_Nlohmann_Read_Text", Json_Anim_Def_Nlohmann_Read_Text },
    { "Json_Anim_Def_Nlohmann_Write", Json_Anim_Def_Nlohmann_Write },
};

[[maybe_unused]] const int registered = [] {
    for (const auto& file : anim_def_files)
        for (const auto& bench : anim_def_benchmarks)
            benchmark::RegisterBenchmark(std::string{bench.name} + "/" + file.name, bench.function, file.path)
                ->Unit(benchmark::kMicrosecond);
    return 0;
}();

} // namespace

} // namespace floormat
