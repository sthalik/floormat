#include "compat/slab-allocator.inl"
#include "compat/slab-allocator-std.hpp"
#include "compat/never-destroyed.hpp"
#include "compat/assert.hpp"
#include "compat/path.hpp"
#include "serialize/json-fwd.hpp"
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>
#include <cr/Algorithms.h>
#include <cr/Array.h>
#include <cr/GrowableArray.h>
#include <cr/Optional.h>
#include <cr/String.h>
#include <cr/StringView.h>
#include <nlohmann/json.hpp>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

constexpr slab::tunables json_tunables_with_superpages_from_arena_base = {
    .bytes_until_superpages = 0, .buffer_source = slab::buffer_source::slabs};
constexpr slab::tunables json_tunables_without_superpages = {.bytes_until_superpages = slab::tunables::no_superpages,
                                                            .buffer_source = slab::buffer_source::slabs};
constexpr slab::tunables json_tunables_without_pool_per_type = {.buffer_source = slab::buffer_source::slabs,
                                                               .has_pool_per_type = false};

template<slab::tunables Tunables>
constinit never_destroyed<slab::memory_resource<void, Tunables>> json_slab_resource;

using std_json = nlohmann::json;

template<slab::tunables Tunables>
struct slab_json_types
{
    template<typename T> using allocator = slab::global_std_allocator<T, &json_slab_resource<Tunables>.value>;
    using string = std::basic_string<char, std::char_traits<char>, allocator<char>>;
    using binary = std::vector<u8, allocator<u8>>;
    using json = nlohmann::basic_json<std::map, std::vector, string, bool, std_json::number_integer_t,
                                      std_json::number_unsigned_t, std_json::number_float_t, allocator,
                                      nlohmann::adl_serializer, binary>;
};

using slab_json = nlohmann_json;
using slab_json_with_superpages_from_arena_base = slab_json_types<json_tunables_with_superpages_from_arena_base>::json;
using slab_json_without_superpages = slab_json_types<json_tunables_without_superpages>::json;
using slab_json_without_pool_per_type = slab_json_types<json_tunables_without_pool_per_type>::json;

// Each text views into a file, whose characters must not move with it.
// A short String keeps its characters inside itself, so files are Array<char>.
struct json_documents
{
    Array<Array<char>> files;
    Array<StringView> texts;

    json_documents();
    StringView add_file(Array<char>&& contents);
};

json_documents::json_documents()
{
    arrayReserve(files, 16);
    arrayReserve(texts, 16);
}

StringView json_documents::add_file(Array<char>&& contents)
{
    arrayAppend(files, std::move(contents));
    return files.back();
}

Array<char> read_file(StringView path)
{
    auto data = Path::read(path);
    fm_assert(data);
    return std::move(*data);
}

void append_json_files(json_documents& docs, StringView dir)
{
    const auto names = Path::list(dir, Path::ListFlag::SkipDotAndDotDot | Path::ListFlag::SortAscending);
    fm_assert(names);
    for (const String& name : *names)
    {
        const String path = Path::join(dir, name);
        if (Path::isDirectory(path))
            append_json_files(docs, path);
        else if (name.hasSuffix(".json"_s))
            arrayAppend(docs.texts, docs.add_file(read_file(path)));
    }
}

json_documents read_floormat_json_files()
{
    json_documents docs;
    if (Path::exists("art/scenery/scenery.json"_s))
        for (StringView dir : {"art/anim"_s, "art/ground"_s, "art/scenery"_s, "art/vobj"_s, "art/walls"_s})
            append_json_files(docs, dir);
    return docs;
}

const json_documents& floormat_json_files()
{
    static const json_documents docs = read_floormat_json_files();
    return docs;
}

json_documents make_generated_document()
{
    std::mt19937_64 rng{0x9e3779b97f4a7c15};
    std_json frames = std_json::array();
    for (u32 i = 0; i < 50000; i++)
    {
        std_json frame = std_json::object();
        frame["name"] = "frame-" + std::to_string(i);
        frame["ground"] = {(u32)(rng() % 256), (u32)(rng() % 256)};
        frame["offset"] = {(i32)(rng() % 64) - 32, (i32)(rng() % 64) - 32};
        frame["size"] = {(u32)(rng() % 128), (u32)(rng() % 192)};
        frame["scale"] = (double)(rng() % 1000) / 1000;
        frame["tags"] = {"walk", "north", "loop"};
        frames.push_back(std::move(frame));
    }
    const std::string text = std_json{{"frames", std::move(frames)}}.dump();
    Array<char> data{NoInit, text.size()};
    Utility::copy(ArrayView<const char>{text.data(), text.size()}, data);
    json_documents docs;
    arrayAppend(docs.texts, docs.add_file(std::move(data)));
    return docs;
}

const json_documents& generated_document()
{
    static const json_documents docs = make_generated_document();
    return docs;
}

const char* external_document_dir()
{
    const char* const dir = std::getenv("FLOORMAT_JSON_BENCH_DIR");
    return dir && *dir ? dir : nullptr;
}

json_documents read_external_documents()
{
    json_documents docs;
    const char* const dir = external_document_dir();
    if (!dir)
        return docs;
    const auto names = Path::list(dir, Path::ListFlag::SkipDirectories | Path::ListFlag::SkipDotAndDotDot |
                                           Path::ListFlag::SortAscending);
    fm_assert(names);
    for (const String& name : *names)
    {
        if (name.hasSuffix(".jsonl"_s))
        {
            const StringView lines = docs.add_file(read_file(Path::join(dir, name)));
            for (StringView line : lines.splitWithoutEmptyParts('\n'))
                arrayAppend(docs.texts, line);
        }
        else if (name.hasSuffix(".json"_s))
            arrayAppend(docs.texts, docs.add_file(read_file(Path::join(dir, name))));
    }
    return docs;
}

const json_documents& external_documents()
{
    static const json_documents docs = read_external_documents();
    return docs;
}

using json_texts = const json_documents& (*)();

usize total_bytes(const json_documents& docs)
{
    usize bytes = 0;
    for (StringView text : docs.texts)
        bytes += text.size();
    return bytes;
}

template<typename Json>
std::vector<Json> parse_all(const json_documents& docs)
{
    std::vector<Json> values;
    values.reserve(docs.texts.size());
    for (StringView text : docs.texts)
        values.push_back(Json::parse(text));
    return values;
}

template<typename Json, json_texts Texts>
void Json_Parse(benchmark::State& state)
{
    const json_documents& docs = Texts();
    if (docs.texts.isEmpty())
        state.SkipWithError("JSON files not installed");
    else
    {
        for (auto _ : state)
            for (StringView text : docs.texts)
            {
                Json value = Json::parse(text);
                benchmark::DoNotOptimize(value);
            }
        state.SetBytesProcessed(state.iterations() * (i64)total_bytes(docs));
    }
}

template<typename Json, json_texts Texts>
void Json_Dump(benchmark::State& state)
{
    const json_documents& docs = Texts();
    if (docs.texts.isEmpty())
        state.SkipWithError("JSON files not installed");
    else
    {
        const std::vector<Json> values = parse_all<Json>(docs);
        for (auto _ : state)
            for (const Json& value : values)
            {
                auto text = value.dump();
                benchmark::DoNotOptimize(text);
            }
        state.SetBytesProcessed(state.iterations() * (i64)total_bytes(docs));
    }
}

template<typename Json, json_texts Texts>
void Json_Copy(benchmark::State& state)
{
    const json_documents& docs = Texts();
    if (docs.texts.isEmpty())
        state.SkipWithError("JSON files not installed");
    else
    {
        const std::vector<Json> values = parse_all<Json>(docs);
        for (auto _ : state)
            for (const Json& value : values)
            {
                Json copy = value;
                benchmark::DoNotOptimize(copy);
            }
        state.SetBytesProcessed(state.iterations() * (i64)total_bytes(docs));
    }
}

template<typename Json, json_texts Texts>
void register_json_cases(const std::string& suffix)
{
    benchmark::RegisterBenchmark("Json_Parse/" + suffix, &Json_Parse<Json, Texts>)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Json_Dump/" + suffix, &Json_Dump<Json, Texts>)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("Json_Copy/" + suffix, &Json_Copy<Json, Texts>)->Unit(benchmark::kMicrosecond);
}

template<typename Json>
void register_json_cases_on_each_document_set(const std::string& suffix)
{
    register_json_cases<Json, &floormat_json_files>("floormat_files/" + suffix);
    register_json_cases<Json, &generated_document>("generated/" + suffix);
    if (external_document_dir())
        register_json_cases<Json, &external_documents>("external/" + suffix);
}

[[maybe_unused]] const int registered = [] {
    register_json_cases<std_json, &floormat_json_files>("floormat_files/std_allocator");
    register_json_cases<slab_json, &floormat_json_files>("floormat_files/single_threaded");
    register_json_cases<std_json, &generated_document>("generated/std_allocator");
    register_json_cases<slab_json, &generated_document>("generated/single_threaded");
    if (external_document_dir())
    {
        register_json_cases<std_json, &external_documents>("external/std_allocator");
        register_json_cases<slab_json, &external_documents>("external/single_threaded");
    }
    register_json_cases_on_each_document_set<slab_json_with_superpages_from_arena_base>(
        "single_threaded/superpages:from_arena_base");
    register_json_cases_on_each_document_set<slab_json_without_superpages>("single_threaded/superpages:off");
    register_json_cases_on_each_document_set<slab_json_without_pool_per_type>("single_threaded/pool_per_type:off");
    return 0;
}();

} // namespace

} // namespace floormat
