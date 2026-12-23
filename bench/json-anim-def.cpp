#include "serialize/json-helper.hpp"
#include "serialize/anim.hpp"
#include "compat/assert.hpp"
#include "compat/path.hpp"
#include "compat/slab-allocator.inl"
#include <cstdio>
#include <string>
#include <type_traits>
#include <cr/Array.h>
#include <cr/Optional.h>
#include <cr/StridedArrayView.h>
#include <cr/String.h>
#include <cr/StringView.h>
#include <Corrade/Utility/Json.h>
#include <Corrade/Utility/JsonWriter.h>
#include <nlohmann/json.hpp>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

using Corrade::Utility::Json;
using Corrade::Utility::JsonToken;
using Corrade::Utility::JsonWriter;

constexpr struct {
    const char* name;
    StringView path;
} anim_def_files[] = {
    { "npc-walk", "art/anim/npc-walk.json"_s },
    { "door-close", "art/scenery/door-close.json"_s },
};

constexpr auto json_writer_options = JsonWriter::Option::Wrap|JsonWriter::Option::TypographicalSpace;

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

bool is_equal_as_json(const anim_def& a, const anim_def& b)
{
    return nlohmann_json(a).dump() == nlohmann_json(b).dump();
}

// decode_vec2() and encode_vec2() keep vec2_serializer's sscanf and snprintf formats,
// so the nlohmann and Corrade cases differ only in the JSON library.
template<typename T>
Math::Vector2<T> decode_vec2(Json& json, JsonToken token)
{
    const auto view = json.parseString(token);
    fm_assert(view);
    const auto str = String::nullTerminatedView(*view);
    using type = std::conditional_t<std::is_signed_v<T>, imax, umax>;
    constexpr auto format_string = std::is_signed_v<T> ? "%jd x %jd%n" : "%ju x %ju%n";
    type x = 0, y = 0;
    int n = 0;
    const int ret = std::sscanf(str.data(), format_string, &x, &y, &n);
    fm_assert(ret == 2 && (usize)n == str.size() && x == (type)(T)x && y == (type)(T)y);
    return { (T)x, (T)y };
}

Vector3b decode_vec3b(Json& json, JsonToken token)
{
    const auto array = json.parseIntArray(token, 3);
    fm_assert(array);
    Vector3b val;
    for (u32 i = 0; i < 3; i++)
    {
        const i32 x = (*array)[i];
        fm_assert(x == (i8)x);
        val[i] = (i8)x;
    }
    return val;
}

String decode_string(Json& json, JsonToken token)
{
    const auto str = json.parseString(token);
    fm_assert(str);
    return *str;
}

u32 decode_u32(Json& json, JsonToken token)
{
    const auto val = json.parseUnsignedInt(token);
    fm_assert(val);
    return *val;
}

template<typename T, T(*decode)(Json&, JsonToken)>
Array<T> decode_array(Json& json, JsonToken token)
{
    const auto array = json.parseArray(token);
    fm_assert(array);
    u32 size = 0;
    for ([[maybe_unused]] const auto item : *array)
        size++;
    auto ret = Array<T>{ValueInit, size};
    for (const auto item : *array)
        ret[item.index()] = decode(json, item.value());
    return ret;
}

anim_frame decode_frame(Json& json, JsonToken token)
{
    const auto object = json.parseObject(token);
    fm_assert(object);
    anim_frame val;
    for (const auto item : *object)
    {
        const StringView key = item.key();
        if (key == "ground"_s)
            val.ground = decode_vec2<i32>(json, item.value());
        else if (key == "offset"_s)
            val.offset = decode_vec2<u32>(json, item.value());
        else if (key == "size"_s)
            val.size = decode_vec2<u32>(json, item.value());
    }
    return val;
}

anim_group decode_group(Json& json, JsonToken token)
{
    const auto object = json.parseObject(token);
    fm_assert(object);
    anim_group val;
    bool has_frames = false, has_mirror_from = false;
    for (const auto item : *object)
    {
        const StringView key = item.key();
        const JsonToken value = item.value();
        if (key == "name"_s)
            val.name = decode_string(json, value);
        else if (key == "mirror-from"_s)
        {
            val.mirror_from = decode_string(json, value);
            has_mirror_from = true;
        }
        else if (key == "frames"_s)
        {
            val.frames = decode_array<anim_frame, decode_frame>(json, value);
            has_frames = true;
        }
        else if (key == "ground"_s)
            val.ground = decode_vec2<u32>(json, value);
        else if (key == "offset"_s)
            val.offset = decode_vec3b(json, value);
        else if (key == "z-offset"_s)
            val.z_offset = decode_vec2<i16>(json, value);
        else if (key == "depth-offset"_s)
            val.depth_offset = decode_vec2<i16>(json, value);
    }
    fm_assert(!val.name.isEmpty());
    fm_assert(has_frames != has_mirror_from);
    return val;
}

anim_scale decode_scale(Json& json, JsonToken token)
{
    const auto array = json.parseArray(token);
    fm_assert(array && token.childCount() == 2);
    const auto type = json.parseString(token[0]);
    fm_assert(type);
    if (*type == "factor"_s)
    {
        const auto factor = json.parseFloat(token[1]);
        fm_assert(factor && *factor > 0 && *factor <= 1);
        return anim_scale::ratio{*factor};
    }
    else if (const bool is_width = *type == "width"_s; is_width || *type == "height"_s)
    {
        const auto size = json.parseUnsignedInt(token[1]);
        fm_assert(size && *size > 0);
        return anim_scale::fixed{*size, is_width};
    }
    else
        fm_abort("invalid anim_scale_type '%.*s'", (int)type->size(), type->data());
}

anim_def decode_anim_def(Json& json)
{
    const auto object = json.parseObject(json.root());
    fm_assert(object);
    anim_def val;
    bool has_scale = false;
    for (const auto item : *object)
    {
        const StringView key = item.key();
        const JsonToken value = item.value();
        if (key == "object_name"_s)
            val.object_name = decode_string(json, value);
        else if (key == "anim_name"_s)
            val.anim_name = decode_string(json, value);
        else if (key == "pixel_size"_s)
            val.pixel_size = decode_vec2<u32>(json, value);
        else if (key == "nframes"_s)
            val.nframes = decode_u32(json, value);
        else if (key == "action-frame"_s)
            val.action_frame = decode_u32(json, value);
        else if (key == "action-frame-2"_s)
            val.action_frame2 = decode_u32(json, value);
        else if (key == "fps"_s)
            val.fps = decode_u32(json, value);
        else if (key == "groups"_s)
            val.groups = decode_array<anim_group, decode_group>(json, value);
        else if (key == "scale"_s)
        {
            val.scale = decode_scale(json, value);
            has_scale = true;
        }
    }
    fm_assert(!val.object_name.isEmpty());
    fm_assert(!val.groups.isEmpty());
    fm_assert(has_scale);
    return val;
}

anim_def decode_anim_def_file(StringView path)
{
    auto json = Json::fromFile(path);
    fm_assert(json);
    return decode_anim_def(*json);
}

anim_def decode_anim_def_text(ArrayView<const char> text)
{
    auto json = Json::fromString(StringView{text});
    fm_assert(json);
    return decode_anim_def(*json);
}

template<typename T>
void encode_vec2(JsonWriter& writer, Math::Vector2<T> val)
{
    char buf[64];
    using type = std::conditional_t<std::is_signed_v<T>, imax, umax>;
    constexpr auto format_string = std::is_signed_v<T> ? "%jd x %jd" : "%ju x %ju";
    const int size = std::snprintf(buf, sizeof(buf), format_string, (type)val[0], (type)val[1]);
    writer.write(StringView{buf, (usize)size});
}

void encode_frame(JsonWriter& writer, const anim_frame& val)
{
    constexpr anim_frame def;
    writer.beginObject();
    if (val.ground != def.ground)
    {
        writer.writeKey("ground"_s);
        encode_vec2(writer, val.ground);
    }
    if (val.offset != def.offset)
    {
        writer.writeKey("offset"_s);
        encode_vec2(writer, val.offset);
    }
    if (val.size != def.size)
    {
        writer.writeKey("size"_s);
        encode_vec2(writer, val.size);
    }
    writer.endObject();
}

// Keys are written in std::map order, as nlohmann_json's dump() writes them.
void encode_group(JsonWriter& writer, const anim_group& val)
{
    const anim_group def{};
    writer.beginObject();
    if (val.depth_offset != def.depth_offset)
    {
        writer.writeKey("depth-offset"_s);
        encode_vec2(writer, val.depth_offset);
    }
    if (val.mirror_from.isEmpty())
    {
        writer.writeKey("frames"_s).beginArray();
        for (const anim_frame& frame : val.frames)
            encode_frame(writer, frame);
        writer.endArray();
    }
    if (val.ground != def.ground)
    {
        writer.writeKey("ground"_s);
        encode_vec2(writer, val.ground);
    }
    if (!val.mirror_from.isEmpty())
        writer.writeKey("mirror-from"_s).write(StringView{val.mirror_from});
    writer.writeKey("name"_s).write(StringView{val.name});
    if (val.offset != def.offset)
    {
        writer.writeKey("offset"_s).beginArray();
        for (u32 i = 0; i < 3; i++)
            writer.write((i32)val.offset[i]);
        writer.endArray();
    }
    if (val.z_offset != def.z_offset)
    {
        writer.writeKey("z-offset"_s);
        encode_vec2(writer, val.z_offset);
    }
    writer.endObject();
}

void encode_scale(JsonWriter& writer, const anim_scale& val)
{
    writer.beginArray();
    switch (val.type)
    {
    case anim_scale_type::fixed:
        writer.write(val.f.is_width ? "width"_s : "height"_s).write(val.f.width_or_height);
        break;
    case anim_scale_type::ratio:
        writer.write("factor"_s).write(val.r.f);
        break;
    case anim_scale_type::invalid:
    case anim_scale_type::COUNT:
        fm_abort("invalid anim_scale_type %u", (unsigned)val.type);
    }
    writer.endArray();
}

void encode_anim_def(JsonWriter& writer, const anim_def& val)
{
    const anim_def def{};
    writer.beginObject();
    if (val.action_frame != def.action_frame)
        writer.writeKey("action-frame"_s).write(val.action_frame);
    if (val.action_frame2 != def.action_frame2)
        writer.writeKey("action-frame-2"_s).write(val.action_frame2);
    if (val.anim_name != def.anim_name)
        writer.writeKey("anim_name"_s).write(StringView{val.anim_name});
    if (val.fps != def.fps)
        writer.writeKey("fps"_s).write(val.fps);
    writer.writeKey("groups"_s).beginArray();
    for (const anim_group& group : val.groups)
        encode_group(writer, group);
    writer.endArray();
    if (val.nframes != def.nframes)
        writer.writeKey("nframes"_s).write(val.nframes);
    writer.writeKey("object_name"_s).write(StringView{val.object_name});
    if (val.pixel_size != def.pixel_size)
    {
        writer.writeKey("pixel_size"_s);
        encode_vec2(writer, val.pixel_size);
    }
    writer.writeKey("scale"_s);
    encode_scale(writer, val.scale);
    writer.endObject();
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
    fm_assert(is_equal_as_json(parse_anim_def(text), json_helper::from_json<anim_def>(path)));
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

void Json_Anim_Def_Corrade_Read_File(benchmark::State& state, StringView path)
{
    fm_assert(is_equal_as_json(decode_anim_def_file(path), json_helper::from_json<anim_def>(path)));
    for (auto _ : state)
    {
        anim_def def = decode_anim_def_file(path);
        benchmark::DoNotOptimize(def);
    }
}

void Json_Anim_Def_Corrade_Read_Text(benchmark::State& state, StringView path)
{
    const Array<char> text = read_file(path);
    fm_assert(is_equal_as_json(decode_anim_def_text(text), json_helper::from_json<anim_def>(path)));
    for (auto _ : state)
    {
        anim_def def = decode_anim_def_text(text);
        benchmark::DoNotOptimize(def);
    }
}

void Json_Anim_Def_Corrade_Write(benchmark::State& state, StringView path)
{
    const anim_def def = json_helper::from_json<anim_def>(path);
    {
        JsonWriter writer{json_writer_options, 2};
        encode_anim_def(writer, def);
        fm_assert(is_equal_as_json(parse_anim_def(writer.toString()), def));
    }
    for (auto _ : state)
    {
        JsonWriter writer{json_writer_options, 2};
        encode_anim_def(writer, def);
        StringView text = writer.toString();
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
    { "Json_Anim_Def_Corrade_Read_File", Json_Anim_Def_Corrade_Read_File },
    { "Json_Anim_Def_Corrade_Read_Text", Json_Anim_Def_Corrade_Read_Text },
    { "Json_Anim_Def_Corrade_Write", Json_Anim_Def_Corrade_Write },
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
