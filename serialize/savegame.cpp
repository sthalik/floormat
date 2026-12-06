#include "binary-writer.inl"
#include "binary-reader.inl"
#include "compat/defs.hpp"
#include "compat/non-const.hpp"
#include "compat/strerror.hpp"
#include "compat/hash.hpp"
#include "compat/exception.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/hash-table-load-factor.hpp"
#include "compat/crc64.hpp"
#include "compat/stl/algorithm/sort.hpp"
#include "compat/nanosecond.inl"

#include "src/ground-atlas.hpp"
#include "src/wall-atlas.hpp"
#include "src/anim-atlas.hpp"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/critter.hpp"
#include "src/light.hpp"
#include "src/hole.hpp"
#include "src/world.hpp"
#include "src/object-storage.inl"

#include "loader/loader.hpp"
#include "loader/vobj-cell.hpp"
#include "loader/anim-cell.hpp"
#include "atlas-type.hpp"

#include <utility>
#include <array>
#include <bit>
#include <compare>
#include <concepts>
#include <cstdio>
#include <vector>
#include <cr/Algorithms.h>
#include <cr/Path.h>
#include <gtl/phmap.hpp>

// ReSharper disable CppDFAUnreachableCode
// ReSharper disable CppDFAUnreachableFunctionCall
// zzReSharper disable CppUseStructuredBinding
/*
NOLINTBEGIN(
  *-missing-std-forward, *-avoid-const-or-ref-data-members,
  *-redundant-member-init, *-redundant-inline-specifier,
  *-rvalue-reference-param-not-moved, *-redundant-casting
)
*/

namespace floormat {

using floormat::Serialize::binary_reader;
using floormat::Serialize::binary_writer;
using floormat::Serialize::atlas_type;
using floormat::Serialize::maybe_byteswap;

namespace {

struct FILE_raii final
{
    explicit FILE_raii(FILE* s) noexcept : s{s} {}
    ~FILE_raii() noexcept { close(); }
    operator FILE*() noexcept { return s; }
    void close() noexcept { if (s) std::fclose(s); s = nullptr; }
private:
    FILE* s;
};

Vector2ub fix_stupid_bbox(Vector2ub bbox_size)
{
    for (auto i = 0u; i < 2; i++)
    {
        auto& val = bbox_size[i];
        if (val == 1)
            val = 2;
        else
            bbox_size[i] &= ~1u;
    }
    return bbox_size;
}

struct string_hasher { CORRADE_ALWAYS_INLINE usize operator()(StringView s) const { return hash_buf(s.data(), s.size()); } };

template<typename T> concept Number = std::is_arithmetic_v<std::remove_cvref_t<T>>;
template<typename T> concept Enum = std::is_enum_v<std::remove_cvref_t<T>>;
template<typename T> concept Vector = Math::IsVector<std::remove_cvref_t<T>>::value;

struct buffer
{
    Array<char> data;
    usize size;

    operator ArrayView<const char>() const { return {&data[0], size}; }
    bool empty() const { return size == 0; }
    buffer() : data{nullptr}, size{0} {}
    buffer(usize len) : data{NoInit, len}, size{len} {}
};

struct size_counter
{
    usize& size;

    template<typename T> requires (std::is_arithmetic_v<T> && std::is_fundamental_v<T>)
    CORRADE_ALWAYS_INLINE void operator()(T) { size += sizeof(T); }
};

struct byte_writer
{
    binary_writer<char*>& s;

    template<typename T> requires (std::is_fundamental_v<T> && std::is_arithmetic_v<T>)
    CORRADE_ALWAYS_INLINE void operator()(T value) { s << value; }
};

struct byte_reader
{
    binary_reader<const char*>& s;

    template<typename T> requires (std::is_fundamental_v<T> && std::is_arithmetic_v<T>)
    CORRADE_ALWAYS_INLINE void operator()(T& value) { value << s; }
};

struct object_header_s
{
    object_id& id;
    object_type& type;
    const chunk* ch;
    local_coords& tile;
};

struct critter_header_s
{
    u32& anim_progress;
};

template<typename Object, typename Proto>
struct flag_field
{
    u8 bits;
    bool(*getter)(const Object&);
    void(*setter)(Proto&, bool);
};

using proto_t  = u16;

// ---------- proto versions ----------
// 19: see old-savegame.cpp
// 20: complete rewrite
// 21: oops, forgot the object counter
// 22: add object::speed
// 23: switch object::delta to 32-bit
// 24: switch object::offset_frac from Vector2us to u16
// 25: add hole objects
// 26: add checksum
// 27: add light radius
// 28: no longer tolerate bbox_size as an odd number
// 29: add critter::anim_speed
// 30: allow bbox_size as an odd number
// 31: drop critter::offset_frac, store object::delta in ns
// 32: add world frame number and game time
// 33: move anim and scenery atlases under art/
// 34: store chunk z as unsigned points above chunk_z_min, move z_offset from hole to object
static constexpr proto_t proto_version = 34;

static constexpr usize string_max          = 512;
static constexpr proto_t proto_version_min  = 20;
static constexpr i32 tile_size_z_before_proto_34 = 192;
static constexpr auto file_magic            = ".floormat.save"_s;
static constexpr auto chunk_magic           = (u16)0xadde;
static constexpr auto object_magic          = (u16)0x0bb0;

using tilemeta = u8;
using atlasid  = u32;
using chunksiz = u32;

template<std::unsigned_integral T> static constexpr T highbit = (T{1} << sizeof(T)*8-1);
template<std::unsigned_integral T> static constexpr T null = T(~highbit<T>);

String migrate_anim_atlas_name(StringView name)
{
    if (name.hasPrefix("anim/"_s))
        return loader_::ANIM_PATH + name.exceptPrefix("anim/"_s);
    else if (name.hasPrefix("scenery/"_s))
        return loader_::SCENERY_PATH + name.exceptPrefix("scenery/"_s);
    else
        return name;
}

template<bool IsNewest> struct visitor_base;
template<> struct visitor_base<true> { [[maybe_unused]] static constexpr proto_t PROTO = proto_version; };
template<> struct visitor_base<false> { proto_t PROTO = (proto_t)-1; };

template<bool IsWriter, bool IsNewest>
struct visitor_ : visitor_base<IsNewest>
{
    using visitor_base<IsNewest>::PROTO;

    explicit visitor_() = default;

    fm_DISABLE_COPY(visitor_);
    fm_DISABLE_MOVE(visitor_);

    template<typename T, typename U> using qual2 = std::conditional_t<IsWriter, const T, U>;
    template<typename T> using qual = std::conditional_t<IsWriter, const T, T>;

    using o_object  = qual2<object, object_proto>;
    using o_critter = qual2<critter, critter_proto>;
    using o_scenery = qual2<scenery, scenery_proto>;
    using o_light   = qual2<light, light_proto>;
    using o_hole    = qual2<hole, hole_proto>;
    using o_sc_g    = qual2<generic_scenery, generic_scenery_proto>;
    using o_sc_door = qual2<door_scenery, door_scenery_proto>;

    template<Number T, typename F> requires (!IsWriter) static CORRADE_ALWAYS_INLINE void visit(T& x, F&& f) { f(x); }
    template<Number T, typename F> requires (IsWriter) static CORRADE_ALWAYS_INLINE void visit(T x, F&& f) { f(x); }

    template<Enum E, typename F> requires (!IsWriter) static CORRADE_ALWAYS_INLINE void visit(E& x, F&& f)
    { using U = std::underlying_type_t<std::remove_cvref_t<E>>; auto xʹ = U(0); f(xʹ); x = E(xʹ); }
    template<Enum E, typename F> requires (IsWriter) static CORRADE_ALWAYS_INLINE void visit(E x, F&& f)
    { using U = std::underlying_type_t<E>; f(static_cast<U>(x)); }

    template<Vector T, typename F> static void visit(T&& x, F&& f)
    {
        constexpr auto N = std::remove_cvref_t<T>::Size;
        for (u32 i = 0; i < N; i++)
            visit(forward<T>(x).data()[i], f);
    }

    template<typename Self, typename F>
    void visit_object_header(this Self& self, o_object& obj, const object_header_s& s, F&& f)
    {
        visit(s.id, f);
        fm_soft_assert(s.id != 0);

        visit(s.type, f);
        if (s.type >= object_type::COUNT || s.type == object_type::none) [[unlikely]]
            fm_throw("invalid object type {}", (int)s.type);
        switch (s.type)
        {
        case object_type::none:
        case object_type::COUNT: fm_assert(false);
        case object_type::light:
        case object_type::hole:
            self.visit(obj.atlas, atlas_type::vobj, f);
            break;
        case object_type::scenery:
            self.visit(obj.atlas, atlas_type::anim, f);
            break;
        case object_type::critter:
            self.visit(obj.atlas, atlas_type::anim, f);
            if constexpr(!IsWriter)
                if (obj.atlas->is_placeholder()) [[unlikely]]
                    obj.atlas = self.critter_placeholder(obj.atlas);
            break;
        }
        fm_debug_assert(obj.atlas);

        self.visit(s.tile, f);
        visit(obj.offset, f);
        if (self.PROTO >= 34) [[likely]]
            visit(obj.z_offset, f);
        visit(obj.bbox_offset, f);
        visit(obj.bbox_size, f);
        if (self.PROTO >= 23) [[likely]]
            visit(obj.delta, f);
        else
        {
            if constexpr(!IsWriter)
            {
                auto delta_ = u16(obj.delta >> 16);
                visit(delta_, f);
                obj.delta = delta_ * 65536u;
            }
            else
            {
                fm_assert(false);
            }
        }
        if constexpr(!IsWriter)
            if (self.PROTO < 31) [[unlikely]]
                obj.delta = object::ns_to_delta(object::fraction_to_ns(obj.delta));
        visit(obj.frame, f);
        // A critter or vobj placeholder has one frame. A scenery one is clamped in read_scenery,
        // after a door's atlas is swapped for one with two frames.
        if constexpr(!IsWriter)
            if (obj.atlas->is_placeholder() && s.type != object_type::scenery) [[unlikely]]
                obj.frame = 0;
        visit(obj.r, f);
        visit(obj.pass, f);
    }

    enum : u8 {
        flag_playable = 1 << 0,
    };

    enum : u8 {
        flag_enabled = 1 << 0,
    };

    enum : u8 {
        flag_active      = 1 << 0,
        flag_closing     = 1 << 1,
        flag_interactive = 1 << 2,
    };

    // MSVC 19.53 can't range-for over a reference template argument in constant evaluation.
    template<auto fields, typename S, typename F>
    static void visit_flags(S& s, F&& f)
    {
        u8 flags = 0;
        if constexpr(IsWriter)
        {
            for (const auto& x : fields)
                flags |= x.bits * x.getter(s);
            visit(flags, f);
        }
        else
        {
            visit(flags, f);
            constexpr u8 known = [] {
                u8 bits = 0;
                for (const auto& x : fields)
                    bits |= x.bits;
                return bits;
            }();
            fm_soft_assert((flags & ~known) == 0);
            for (const auto& x : fields)
                x.setter(s, flags & x.bits);
        }
    }

    template<typename F> void visit_scenery_proto(o_sc_g& s, F&& f)
    {
        using O = generic_scenery;
        using P = generic_scenery_proto;
        constexpr auto fields = std::to_array<flag_field<O, P>>({
            { flag_active,
              [](const O& sc) { return !!sc.active; },
              [](P& sc, bool value) { sc.active = value; }
            },
            { flag_interactive,
              [](const O& sc) { return !!sc.interactive; },
              [](P& sc, bool value) { sc.interactive = value; }
            },
        });
        visit_flags<fields>(s, f);
    }

    template<typename F> void visit_scenery_proto(o_sc_door& s, F&& f)
    {
        using O = door_scenery;
        using P = door_scenery_proto;
        constexpr auto fields = std::to_array<flag_field<O, P>>({
            { flag_active,
              [](const O& sc) { return !!sc.active; },
              [](P& sc, bool value) { sc.active = value; }
            },
            { flag_closing,
              [](const O& sc) { return !!sc.closing; },
              [](P& sc, bool value) { sc.closing = value; }
            },
            { flag_interactive,
              [](const O& sc) { return !!sc.interactive; },
              [](P& sc, bool value) { sc.interactive = value; }
            },
        });
        visit_flags<fields>(s, f);
    }

    template<typename Self, typename F>
    void visit_object_proto(this Self& self, o_critter& obj, critter_header_s&& s, F&& f)
    {
        self.visit(obj.name, f);

        if (self.PROTO >= 22) [[likely]]
            visit(obj.speed, f);
        fm_soft_assert(obj.speed >= 0);

        if (self.PROTO >= 29) [[likely]]
            visit(obj.anim_speed, f);
        else if constexpr(IsWriter)
            fm_assert(false);
        else
            obj.anim_speed = 1;
        fm_soft_assert(obj.anim_speed >= 0 && obj.anim_speed <= 64);

        if (self.PROTO >= 29) [[likely]]
            visit(s.anim_progress, f);
        else if constexpr(IsWriter)
            fm_assert(false);
        else
            s.anim_progress = 0;
        fm_soft_assert(s.anim_progress < anim_speed_unit);

        if (self.PROTO < 31) [[unlikely]]
        {
            if constexpr(IsWriter)
                fm_assert(false);
            else if (self.PROTO >= 24)
            {
                // path length × 32768, and a pixel of path cost a frame
                u16 offset_frac;
                visit(offset_frac, f);
                // a 1-frame atlas can have fps 0
                if (const auto fps = obj.atlas->info().fps)
                    obj.delta = object::ns_to_delta(Ns{obj.delta} + (Second / fps) * (double(offset_frac) / 32768));
            }
            else
            {
                Vector2us offset_frac;
                visit(offset_frac, f);
            }
        }

        using O = critter;
        using P = critter_proto;
        constexpr auto fields = std::to_array<flag_field<O, P>>({
            { flag_playable,
              [](const O& c) { return !!c.playable; },
              [](P& c, bool value) { c.playable = value; }
            },
        });
        visit_flags<fields>(obj, f);
    }

    template<typename F>
    void visit_object_proto(o_light& s, std::nullptr_t, F&& f)
    {
        visit(s.max_distance, f);
        fm_soft_assert(s.max_distance >= 0);
        if (PROTO >= 27) [[likely]]
            visit(s.radius, f);
        fm_soft_assert(s.radius >= 0);
        visit(s.color, f);
        visit(s.falloff, f);

        using O = light;
        using P = light_proto;
        constexpr auto fields = std::to_array<flag_field<O, P>>({
            { flag_enabled,
              [](const O& l) { return !!l.enabled; },
              [](P& l, bool value) { l.enabled = value; }
            },
        });
        visit_flags<fields>(s, f);
    }

    template<typename F>
    void visit_object_proto(o_hole& s, std::nullptr_t, F&& f)
    {
        using O = hole;
        using P = hole_proto;
        constexpr auto fields = std::to_array<flag_field<O, P>>({
            { flag_enabled,
              [](const O& h) { return !!h.flags.enabled; },
              [](P& h, bool value) { h.flags.enabled = value; }
            },
        });
        visit_flags<fields>(s, f);

        if constexpr (IsWriter)
            visit(s.height, f);
        else if (PROTO >= 34) [[likely]]
            visit(s.height, f);
        else
        {
            u8 elevation;
            visit(elevation, f);
            visit(s.height, f);
            if (elevation < tile_size_z) [[likely]]
                s.z_offset = elevation;
            else
            {
                // An elevation of tile_size_z or more cut nothing.
                s.z_offset = tile_size_z - 1;
                s.height = 0;
            }
        }
    }
};

constexpr usize vector_initial_size = 128, hash_initial_size = vector_initial_size*2;

struct writer final : visitor_<true, true>
{
    using visitor_<true, true>::visit;

    struct serialized_atlas
    {
        [[maybe_unused]] buffer buf;
        [[maybe_unused]] const void* atlas;
        [[maybe_unused]] atlas_type type;
    };

    struct serialized_chunk
    {
        buffer buf{};
        const chunk* c;
    };

    const world& w;

    std::vector<StringView> string_array{};
    gtl::flat_hash_map<StringView, u32, string_hasher> string_map{hash_initial_size};

    std::vector<serialized_atlas> atlas_array{};
    gtl::flat_hash_map<const void*, u32> atlas_map{hash_initial_size};

    std::vector<serialized_chunk> chunk_array{};

    buffer header_buf{}, string_buf{};

    explicit writer(const world& w) : w{ w } {}

    template<typename F> static void visit(const local_coords& pt, F&& f) { visit(pt.to_index(), f); }
    template<typename F> void visit(StringView name, F&& f) { visit(intern_string(name), f); }

    template<typename F> void visit(qual<bptr<anim_atlas>>& a, atlas_type type, F&& f)
    { atlasid id = intern_atlas(a.get(), type); visit(id, f); }

    template<typename F> void write_scenery_proto(const scenery& obj, F&& f)
    {
        auto sc_type = obj.scenery_type();
        fm_debug_assert(sc_type != scenery_type::none && sc_type < scenery_type::COUNT);
        visit(sc_type, f);
        switch (sc_type)
        {
        case scenery_type::generic: visit_scenery_proto(static_cast<const generic_scenery&>(obj), f); break;
        case scenery_type::door:    visit_scenery_proto(static_cast<const door_scenery&>(obj), f); break;
        case scenery_type::none:
        case scenery_type::COUNT:
            fm_assert(false);
        }
    }

    template<typename F> void write_object(o_object& obj, const chunk* c, F&& f)
    {
        auto id = obj.id;
        auto type = obj.type();
        auto tile = obj.coord.local();
        const object_header_s s{
            .id = id,
            .type = type,
            .ch = c,
            .tile = tile,
        };
        visit_object_header(obj, s, f);
        fm_assert(s.id != 0);
        switch (type)
        {
        case object_type::none:
        case object_type::COUNT:
            break;
        case object_type::critter:
        {
            const auto& C = static_cast<const critter&>(obj);
            u32 anim_progress = C.anim_progress;
            critter_header_s cr = {
                .anim_progress = anim_progress,
            };
            visit_object_proto(C, move(cr), f);
            goto ok;
        }
        case object_type::light:
            visit_object_proto(static_cast<const light&>(obj), {}, f);
            goto ok;
        case object_type::hole:
            visit_object_proto(static_cast<const hole&>(obj), {}, f);
            goto ok;
        case object_type::scenery:
            write_scenery_proto(static_cast<const scenery&>(obj), f);
            goto ok;
        }
        fm_assert(false);
ok:     void();
    }

    template<typename F> void intern_atlas_(const void* atlas, atlas_type type, F&& f)
    {
        visit(type, f);

        StringView name;

        if (type >= atlas_type::COUNT || type == atlas_type::none) [[unlikely]]
            fm_abort("invalid atlas type '%d'", (int)type);
        switch (type)
        {
        case atlas_type::ground:
            name = static_cast<const ground_atlas*>(atlas)->name(); break;
        case atlas_type::wall:
            name = static_cast<const wall_atlas*>(atlas)->name(); break;
        case atlas_type::vobj:
        case atlas_type::anim:
            name = static_cast<const anim_atlas*>(atlas)->name(); break;
        case atlas_type::none:
        case atlas_type::COUNT: std::unreachable();
        }
        visit(intern_string(name), f);
    }

    [[nodiscard]] atlasid intern_atlas(const void* atlas, atlas_type type)
    {
        atlas_array.reserve(vector_initial_size);
        fm_assert(atlas != nullptr);
        auto [kv, fresh] = atlas_map.try_emplace(atlas, (u32)-1);
        if (!fresh)
        {
            fm_debug_assert(kv->second != (u32)-1);
            return kv->second;
        }
        else
        {
            usize len = 0;
            intern_atlas_(atlas, type, size_counter{len});
            fm_assert(len > 0);

            buffer buf{len};
            binary_writer<char*> s{&buf.data[0], buf.size};
            intern_atlas_(atlas, type, byte_writer{s});
            auto id = (u32)atlas_array.size();
            fm_assert(s.bytes_written() == s.bytes_allocated());
            atlas_array.emplace_back(move(buf), atlas, type);
            kv->second = id;
            fm_assert(id < null<atlasid>);
            return atlasid{id};
        }
    }

    atlasid maybe_intern_atlas(const void* atlas, atlas_type type)
    {
        if (!atlas)
            return null<atlasid>;
        else
            return intern_atlas(atlas, type);
    }

    atlasid intern_string(StringView str)
    {
        string_array.reserve(vector_initial_size);
        fm_assert(!str.find('\0'));
        Hash::set_separate_chaining_load_factor(string_map, string_map.size()+1);
        auto [pair, fresh] = string_map.try_emplace(str, (u32)string_array.size());
        if (fresh)
            string_array.emplace_back(str);
        return pair->second;
    }

    template<typename F> void serialize_objects_(const chunk& c, F&& f)
    {
        u32 count = 0;
        for (const object& obj : c.objects())
        {
            if (obj.ephemeral)
                continue;
            count++;
        }
        visit(count, f);

        for (const object& obj : c.objects())
        {
            if (obj.ephemeral)
                continue;
            auto magic = object_magic;
            visit(magic, f);
            write_object(obj, &obj.chunk(), f);
        }
    }

    void serialize_tile_(auto&& g, u32& i, auto&& f)
    {
        using INT = std::decay_t<decltype(g(i))>;
        static_assert(std::is_unsigned_v<INT>);
        const auto a = INT{ g(i) };
        fm_assert(a == null<INT> || a < null<INT>);
        u32 num_idempotent = 0;

        for (u32 j = i+1; j < TILE_COUNT; j++)
            if (a != g(j))
                break;
            else if ((usize)num_idempotent + 1uz == (usize)null<INT>)
                break;
            else
                num_idempotent++;

        if (num_idempotent)
        {
            INT num = highbit<INT> | INT(num_idempotent);
            visit(num, f);
        }

        visit(a, f);

        i += num_idempotent;
        fm_debug_assert(i <= TILE_COUNT);
    }

    void serialize_chunk_(const chunk& c, buffer& buf)
    {
        const auto fn = [this](const chunk& ch, auto&& f)
        {
            static_assert(null<u8> == 127 && highbit<u8> == 128);
            static_assert(null<u32> == 0x7fffffff && highbit<u32> == 0x80000000);
            auto magic = chunk_magic;
            visit(magic, f);
            const auto coord = ch.coord();
            visit(coord.x, f);
            visit(coord.y, f);
            visit((u16)(coord.z * tile_size_z - most_negative_point_z), f);
            for (u32 i = 0; i < TILE_COUNT; i++)
                serialize_tile_([&](u32 index) {
                    return maybe_intern_atlas(ch[index].ground_atlas(), atlas_type::ground);
                }, i, f);
            for (u32 i = 0; i < TILE_COUNT; i++)
                serialize_tile_([&](u32 index) {
                    return maybe_intern_atlas(ch[index].wall_north_atlas(), atlas_type::wall);
                }, i, f);
            for (u32 i = 0; i < TILE_COUNT; i++)
                serialize_tile_([&](u32 index) {
                    return maybe_intern_atlas(ch[index].wall_west_atlas(), atlas_type::wall);
                }, i, f);
            for (u32 i = 0; i < TILE_COUNT; i++)
                serialize_tile_([&](u32 index) {
                    auto v = ch[index].ground().variant; return v == (variant_t)-1 ? null<variant_t> : v;
                }, i, f);
            for (u32 i = 0; i < TILE_COUNT; i++)
                serialize_tile_([&ch](u32 index) {
                    auto v = ch[index].wall_north().variant; return v == (variant_t)-1 ? null<variant_t> : v;
                }, i, f);
            for (u32 i = 0; i < TILE_COUNT; i++)
                serialize_tile_([&ch](u32 index) {
                    auto v = ch[index].wall_west().variant; return v == (variant_t)-1 ? null<variant_t> : v;
                }, i, f);

            serialize_objects_(ch, f);
        };

        usize len = 0;
        auto ctr = size_counter{len};
        fn(c, ctr);
        fm_assert(len > 0);

        buf = buffer{len};
        binary_writer<char*> s{&buf.data[0], buf.size};
        byte_writer b{s};
        fn(c, b);
        fm_assert(s.bytes_written() == s.bytes_allocated());
    }

    template<typename F> void serialize_header_(F&& f)
    {
        fm_assert(header_buf.empty());
        for (char c : file_magic)
            visit(c, f);
        visit(proto_version, f);
        visit(w.object_counter(), f);
        visit(w.frame_no(), f);
        visit(w.game_time().stamp, f);
        auto nstrings = (u32)string_array.size(),
             natlases = (u32)atlas_array.size(),
             nchunks  = (u32)chunk_array.size();
        visit(nstrings, f);
        visit(natlases, f);
        visit(nchunks, f);
    }

    void serialize_strings_()
    {
        fm_assert(string_buf.empty());
        usize len = 0;
        for (const auto& s : string_array)
            len += s.size() + 1;
        buffer buf{len};
        binary_writer b{buf.data.begin(), buf.size};
        for (const auto& s : string_array)
        {
            fm_assert(s.size() < string_max);
            b.write_asciiz_string(s);
        }
        fm_assert(b.bytes_written() == b.bytes_allocated());
        string_buf = move(buf);
    }

    void serialize_world()
    {
        fm_assert(string_array.empty());
        fm_assert(header_buf.empty());
        fm_assert(string_buf.empty());
        fm_assert(atlas_array.empty());
        fm_assert(chunk_array.empty());

        for (const chunk& c : w.chunks())
            chunk_array.push_back({.c = &c });

        std::sort(chunk_array.begin(), chunk_array.end(), [](const auto& c1, const auto& c2) {
            auto a = c1.c->coord(), b = c2.c->coord();
            return std::tuple{a.z, a.y, a.x} <=> std::tuple{b.z, b.y, b.x} == std::strong_ordering::less;
        });

        for (auto& [buf, c] : chunk_array)
            serialize_chunk_(*c, buf);

        {
            usize len = 0;
            serialize_header_(size_counter{len});
            fm_assert(len > 0);

            buffer hdr{len};
            binary_writer s{&hdr.data[0], hdr.size};
            serialize_header_(byte_writer{s});
            fm_assert(s.bytes_written() == s.bytes_allocated());
            header_buf = move(hdr);
        }

        serialize_strings_();
    }
};

void my_fwrite(FILE_raii& f, const buffer& buf, char(&errbuf)[128])
{
    if (buf.size > 0) [[likely]]
        if (auto len = std::fwrite(&buf.data[0], buf.size, 1, f);
            len != 1)
        {
            int error = errno;
            fm_abort("fwrite: %s", get_error_string(errbuf, error).data());
        }
}

} // namespace

void world::serialize(StringView filename)
{
    collect(true);
    char errbuf[128];
    fm_assert(filename.flags() & StringViewFlag::NullTerminated);
    if (Path::exists(filename))
        Path::remove(filename);
    FILE_raii file{std::fopen(filename.data(), "wb")};
    if (!file)
    {
        int error = errno;
        fm_abort("fopen(\"%s\", \"w\"): %s", filename.data(), get_error_string(errbuf, error).data());
    }

    {
        u64 crc_state = Hash::CRC64_INITIALIZER;

        const auto write = [&](const buffer& buf) {
            crc_state = Hash::crc64_update(crc_state, buf.data.data(), buf.size);
            my_fwrite(file, buf, errbuf);
        };

        struct writer writer{*this};
        const bool is_empty = size() == 0;
        writer.serialize_world();
        fm_assert(!writer.header_buf.empty());
        if (!is_empty)
        {
            fm_assert(!writer.string_buf.empty());
            fm_assert(!writer.string_array.empty());
            fm_assert(!writer.string_map.empty());
            fm_assert(!writer.atlas_array.empty());
            fm_assert(!writer.atlas_map.empty());
            fm_assert(!writer.chunk_array.empty());
        }
        write(writer.header_buf);
        write(writer.string_buf);
        for (const auto& x : writer.atlas_array)
        {
            fm_assert(!x.buf.empty());
            write(x.buf);
        }
        for (const auto& x : writer.chunk_array)
        {
            fm_assert(!x.buf.empty());
            write(x.buf);
        }
        {
            struct crc_buf {
                char buf[sizeof crc_state];
            } crc = std::bit_cast<crc_buf>(maybe_byteswap(crc_state));
            if (auto len = std::fwrite(crc.buf, sizeof crc_state, 1, file);
                len != 1)
            {
                int error = errno;
                fm_abort("fwrite: %s", get_error_string(errbuf, error).data());
            }
        }
    }

    if (int ret = std::fflush(file); ret != 0)
    {
        int error = errno;
        fm_abort("fflush: %s", get_error_string(errbuf, error).data());
    }
}

namespace {

template<atlas_type Type> struct atlas_from_type;
template<> struct atlas_from_type<atlas_type::ground> { using Type = ground_atlas; };
template<> struct atlas_from_type<atlas_type::wall> { using Type = wall_atlas; };
template<> struct atlas_from_type<atlas_type::anim> { using Type = anim_atlas; };
template<> struct atlas_from_type<atlas_type::vobj> { using Type = anim_atlas; };

template<bool IsNewest>
struct reader final : visitor_<false, IsNewest>
{
    using visitor_<false, IsNewest>::visit;
    using visitor_<false, IsNewest>::visit_object_proto;
    using visitor_<false, IsNewest>::visit_object_header;
    using visitor_<false, IsNewest>::visit_scenery_proto;
    using visitor_<false, IsNewest>::PROTO;

    struct atlas_pair
    {
        void* atlas;
        atlas_type type;
        bptr<ground_atlas> ground;
        bptr<wall_atlas> wall;
        bptr<anim_atlas> anim, critter_anim, door_anim;
    };

    // A critter on an fps-0 placeholder never walks, and the missing atlas's fps is unknown. A door
    // needs a closed and an open frame, and fps > 0 for update() to step between them. Other scenery
    // placeholders stay at fps 0, since is_dynamic() is fps > 0.
    static constexpr u32 critter_placeholder_fps = 30;
    static constexpr placeholder_anim_params door_placeholder_params = { .fps = 30, .nframes = 2 };

    std::vector<StringView> strings;
    std::vector<atlas_pair> atlases;
    object_id object_counter = world::object_counter_init;
    u64 frame_no;
    Ns game_time;
    u32 nstrings = 0, natlases = 0, nchunks = 0;

    class world& w;
    loader_policy asset_policy;

    reader(class world& w, loader_policy policy) :
        frame_no{w.frame_no()}, game_time{w.game_time()}, w{w}, asset_policy{policy}
    {}

    atlas_pair& atlas_pair_of(const bptr<anim_atlas>& a)
    {
        for (auto& x : atlases)
            if (x.anim == a)
                return x;
        fm_abort("placeholder '%s' isn't in the atlas table", a->name().data());
    }

    const bptr<anim_atlas>& critter_placeholder(const bptr<anim_atlas>& a)
    {
        auto& x = atlas_pair_of(a);
        if (!x.critter_anim)
            x.critter_anim = loader.make_placeholder_anim_atlas(a->name(), {.fps = critter_placeholder_fps});
        return x.critter_anim;
    }

    const bptr<anim_atlas>& door_placeholder(const bptr<anim_atlas>& a)
    {
        auto& x = atlas_pair_of(a);
        if (!x.door_anim)
            x.door_anim = loader.make_placeholder_anim_atlas(a->name(), door_placeholder_params);
        return x.door_anim;
    }

    template<typename F> void visit(String& str, F&& f)
    { atlasid id; f(id); str = get_string(id); }

    template<typename F> static void visit(local_coords& pt, F&& f)
    { u8 i; f(i); pt = local_coords{i}; }

    template<typename F> void visit(bptr<anim_atlas>& a, atlas_type type, F&& f)
    {
        atlasid id = (atlasid)-1;
        f(id);
        switch (type)
        {
        case atlas_type::ground:
        case atlas_type::wall:
        case atlas_type::none:
        default:
            fm_throw("invalid atlas type {}", (int)type);
        case atlas_type::anim:
            a = get_atlas_pair(id, atlas_type::anim).anim;
            break;
        case atlas_type::vobj:
            a = loader.vobj(get_atlas<atlas_type::vobj>(id)).atlas;
            break;
        }
    }

    template<typename F>
    void read_scenery(bptr<scenery>& ret, const object_proto& pʹ, const object_header_s& h, F&& f)
    {
        const auto coord = global_coords{h.ch->coord(), h.tile};
        auto sc_type = scenery_type::none;
        visit(sc_type, f);

        scenery_proto sc;
        static_cast<object_proto&>(sc) = pʹ;

        switch (sc_type)
        {
        case scenery_type::none:
        case scenery_type::COUNT:
            break;
        case scenery_type::generic: {
            generic_scenery_proto p;
            visit_scenery_proto(p, f);
            sc.subtype = move(p);
            goto ok;
        }
        case scenery_type::door: {
            door_scenery_proto p;
            visit_scenery_proto(p, f);
            if (sc.atlas->is_placeholder()) [[unlikely]]
                sc.atlas = door_placeholder(sc.atlas);
            else if (!p.active)
            {
                // door_scenery::activate() asserts a resting door is on frame 0 or the last one. A door
                // saved on the 2-frame placeholder is on frame 1 when closed, which is mid-swing in
                // the real atlas, so it moves to the end that its pass mode says.
                const auto last = sc.atlas->info().nframes - 1;
                if (sc.frame != 0 && sc.frame != last)
                    sc.frame = (u16)(sc.pass == pass_mode::blocked ? last : 0u);
            }
            sc.subtype = move(p);
            goto ok;
        }
        }
        fm_throw("invalid sc_type {}", (int)sc_type);
ok:
        // The header leaves a scenery placeholder's frame alone. object's ctor asserts
        // frame < nframes, so the frame is clamped against the final atlas.
        if (sc.atlas->is_placeholder()) [[unlikely]]
            sc.frame = (u16)Math::min<u32>(sc.frame, sc.atlas->info().nframes - 1);
        ret = w.make_scenery(h.id, coord, move(sc));
    }

    template<typename Obj, typename Proto, typename Header>
    bptr<object> make_object(const object_header_s& h0, object_proto&& p0, Header&& h, auto&& f)
    {
        fm_soft_assert(h0.id  != 0);

        const auto coord = global_coords{h0.ch->coord(), h0.tile};
        Proto p{};

        static_cast<object_proto&>(p) = move(p0);
        visit_object_proto(p, move(h), f);

        return w.make_object<Obj>(h0.id, coord, move(p));
    }

    template<typename F> void read_object(chunk* ch, F&& f)
    {
        bptr<object> obj;
        object_id id = 0;
        auto type = object_type::none;
        local_coords tile;

        object_header_s s{
            .id = id,
            .type = type,
            .ch = ch,
            .tile = tile,
        };

        object_proto p;
        visit_object_header(p, s, f);
        fm_soft_assert(!(id >> object_table::key_bits));
        fm_soft_assert(p.z_offset < tile_size_z);
        if (PROTO < 28) [[unlikely]]
            p.bbox_size = fix_stupid_bbox(p.bbox_size);

        switch (type)
        {
        case object_type::none:
        case object_type::COUNT:
            break;
        case object_type::critter: {
            u32 anim_progress = 0;
            critter_header_s h{
                .anim_progress = anim_progress,
            };
            obj = make_object<critter, critter_proto, critter_header_s>(s, move(p), move(h), f);
            static_cast<critter&>(*obj).anim_progress = anim_progress;
            goto ok;
        }
        case object_type::light:
            obj = make_object<light, light_proto, std::nullptr_t>(s, move(p), {}, f);
            goto ok;
        case object_type::hole:
            obj = make_object<hole, hole_proto, std::nullptr_t>(s, move(p), {}, f);
            goto ok;
        case object_type::scenery: {
            bptr<scenery> objʹ;
            read_scenery(objʹ, move(p), s, f);
            obj = move(objʹ);
            goto ok;
        }
        }
        fm_throw("invalid object_type {}", (int)type);
ok:
        fm_assert(obj);
        fm_debug_assert(&obj->chunk() == ch);
        //non_const(obj->id) = id;
        //non_const(obj->c) = ch;
        non_const(obj->coord) = {ch->coord(), tile};

        if (PROTO >= 21) [[likely]]
            fm_soft_assert(object_counter >= id);
        else if (PROTO == 20) [[unlikely]]
            object_counter = Math::max(object_counter, id);
    }

    static proto_t deserialize_header_1(binary_reader<const char*>& s)
    {
        proto_t proto;
        auto magic = s.read<file_magic.size()>();
        fm_soft_assert(StringView{magic.data(), magic.size()} == file_magic);
        proto << s;
        return proto;
    }

    bool deserialize_header_(binary_reader<const char*>& s, ArrayView<const char> buf, proto_t proto)
    {
        fm_assert(IsNewest || PROTO == (proto_t)-1);

        if constexpr(!IsNewest)
            PROTO = proto;

        if (PROTO < proto_version_min && PROTO > 0)
        {
            w.deserialize_old(w, buf.exceptPrefix(s.bytes_read()), PROTO, asset_policy);
            return true;
        }
        else
        {
            fm_soft_assert(PROTO >= proto_version_min);
            fm_soft_assert(PROTO <= proto_version);
            if (PROTO >= 21) [[likely]]
            {
                object_counter << s;
                fm_soft_assert(object_counter >= world::object_counter_init);
                fm_soft_assert(!(object_counter >> object_table::key_bits));
            }
            if (PROTO >= 32) [[likely]]
            {
                frame_no << s;
                game_time.stamp << s;
                fm_soft_assert(frame_no != 0);
            }
            nstrings << s;
            natlases << s;
            nchunks << s;
            return false;
        }
    }

    StringView get_string(atlasid id)
    {
        fm_soft_assert(id < strings.size());
        return strings[id];
    }

    const atlas_pair& get_atlas_pair(atlasid id, atlas_type type)
    {
        fm_soft_assert(id < atlases.size());
        const auto& x = atlases[id];
        fm_soft_assert(x.type == type);
        return x;
    }

    template<atlas_type Type> StringView get_atlas(atlasid id)
    {
        using atlas_type = atlas_from_type<Type>::Type;
        const auto* atlasʹ = static_cast<const atlas_type*>(get_atlas_pair(id, Type).atlas);
        return atlasʹ->name();
    }

    void deserialize_strings_(binary_reader<const char*>& s)
    {
        fm_assert(strings.empty());
        strings.reserve(nstrings);
        for (u32 i = 0; i < nstrings; i++)
        {
            auto str = s.read_asciiz_string_();
            strings.emplace_back(str);
        }
    }

    void deserialize_atlases(binary_reader<const char*>& s)
    {
        for (u32 i = 0; i < natlases; i++)
        {
            auto type = (atlas_type)s.read<std::underlying_type_t<atlas_type>>();
            atlasid id; id << s;
            auto str = get_string(id);
            void* atlas = nullptr;
            bptr<ground_atlas> ground;
            bptr<wall_atlas> wall;
            bptr<anim_atlas> anim;
            // A missing atlas gets a placeholder of its own, named after it so that saving again
            // keeps the name, and owned here so that the loader keeps nothing.
            switch (type)
            {
            default: fm_throw("invalid atlas_type {}", (usize)type);
            case atlas_type::none: break;
            case atlas_type::ground:
                ground = loader.ground_atlas(str, asset_policy);
                if (ground->is_placeholder()) [[unlikely]]
                    ground = loader.make_placeholder_ground_atlas(str);
                atlas = &*ground;
                break;
            case atlas_type::wall:
                wall = loader.wall_atlas(str, asset_policy);
                if (wall->is_placeholder()) [[unlikely]]
                    wall = loader.make_placeholder_wall_atlas(str);
                atlas = &*wall;
                break;
            case atlas_type::anim: {
                String migrated_name;
                if (PROTO < 33) [[unlikely]]
                {
                    migrated_name = migrate_anim_atlas_name(str);
                    str = migrated_name;
                }
                anim = loader.anim_atlas(str, {}, asset_policy);
                if (anim->is_placeholder()) [[unlikely]]
                    anim = loader.make_placeholder_anim_atlas(str, {});
                atlas = &*anim;
                break;
            }
            case atlas_type::vobj:
                atlas = loader.vobj(str).atlas.get();
                break;
            }
            atlases.push_back({
                .atlas = atlas, .type = type,
                .ground = move(ground), .wall = move(wall), .anim = move(anim), .critter_anim = {}, .door_anim = {},
            });
        }
    }

    template<typename INT> void deserialize_tile_part(auto&& g, u32& i, byte_reader& r)
    {
        INT num;
        u32 num_idempotent = 0;

        visit(num, r);

        if (num & highbit<INT>)
        {
            num_idempotent = num & ~highbit<INT>;
            visit(num, r);
        }
        fm_soft_assert(i + num_idempotent < TILE_COUNT);

        if (num != null<INT>)
            for (u32 j = 0; j <= num_idempotent; j++)
                g(i+j, num);

        i += num_idempotent;
    }

    void deserialize_objects_(chunk& c, byte_reader& r)
    {
        u32 count;
        visit(count, r);

        for (u32 i = 0; i < count; i++)
        {
            using magic_type = std::decay_t<decltype(object_magic)>;
            magic_type magic;
            visit(magic, r);
            fm_soft_assert(magic == object_magic);
            (void)read_object(&c, r);
        }

        c.sort_objects();
        fm_soft_assert(count == c.objects().size());
    }

    void deserialize_chunk_(binary_reader<const char*>& s)
    {
        auto r = byte_reader{s};

        using magic_type = std::decay_t<decltype(chunk_magic)>;
        magic_type magic; magic << s;
        fm_soft_assert(magic == chunk_magic);

        i16 x, y;
        i32 z_points;
        visit(x, r);
        visit(y, r);
        if (PROTO >= 34) [[likely]]
        {
            u16 z_points_above_min;
            visit(z_points_above_min, r);
            z_points = z_points_above_min + most_negative_point_z;
        }
        else
        {
            i8 z;
            visit(z, r);
            z_points = z * tile_size_z_before_proto_34;
        }
        fm_soft_assert(x >= chunk_xy_min && x <= chunk_xy_max && y >= chunk_xy_min && y <= chunk_xy_max);
        fm_soft_assert(z_points % tile_size_z == 0);
        const auto z = z_points / tile_size_z;
        fm_soft_assert(z >= chunk_z_min && z <= chunk_z_max);
        auto& c = w[chunk_coords_{x, y, (i8)z}];

        auto ground = Pointer<chunk::ground_stuff>{InPlaceInit};
        auto walls = Pointer<chunk::wall_stuff>{InPlaceInit};
        for (u32 i = 0; i < TILE_COUNT; i++)
            deserialize_tile_part<atlasid>([&](u32 t, u32 id) {
                ground->atlases[t] = get_atlas_pair(id, atlas_type::ground).ground;
                ground->variants[t] = (variant_t)-1;
            }, i, r);
        for (u32 i = 0; i < TILE_COUNT; i++)
            deserialize_tile_part<atlasid>([&](u32 t, u32 id) {
                walls->atlases[t*2+0] = get_atlas_pair(id, atlas_type::wall).wall;
                walls->variants[t*2+0] = (variant_t)-1;
            }, i, r);
        for (u32 i = 0; i < TILE_COUNT; i++)
            deserialize_tile_part<atlasid>([&](u32 t, u32 id) {
                walls->atlases[t*2+1] = get_atlas_pair(id, atlas_type::wall).wall;
                walls->variants[t*2+1] = (variant_t)-1;
            }, i, r);
        for (u32 i = 0; i < TILE_COUNT; i++)
            deserialize_tile_part<variant_t>([&](u32 t, variant_t id) { ground->variants[t] = id; }, i, r);
        for (u32 i = 0; i < TILE_COUNT; i++)
            deserialize_tile_part<variant_t>([&](u32 t, variant_t id) { walls->variants[t*2+0] = id; }, i, r);
        for (u32 i = 0; i < TILE_COUNT; i++)
            deserialize_tile_part<variant_t>([&](u32 t, variant_t id) { walls->variants[t*2+1] = id; }, i, r);
        c.set_tiles(move(ground), move(walls));

        deserialize_objects_(c, r);
    }

    void deserialize_world(binary_reader<const char*>& s, ArrayView<const char> buf, proto_t proto)
    {
        if (deserialize_header_(s, buf, proto))
            return;
        deserialize_strings_(s);
        deserialize_atlases(s);
        for (u32 i = 0; i < nchunks; i++)
            deserialize_chunk_(s);
        fm_soft_assert(object_counter);
        w.set_object_counter(object_counter);
        if (PROTO >= 26)
            (void)s.read<sizeof Hash::CRC64_INITIALIZER>();
        s.assert_end();
    }
};

} // namespace

class world world::deserialize(StringView filename, loader_policy asset_policy) noexcept(false)
{
    buffer buf;

    fm_soft_assert(filename.flags() & StringViewFlag::NullTerminated);
    {
        FILE_raii f{std::fopen(filename.data(), "rb")};
        char errbuf[128];
        if (!f)
            fm_throw("fopen(\"{}\", \"r\"): {}", filename, get_error_string(errbuf));
        if (int ret = std::fseek(f, 0, SEEK_END); ret != 0)
            fm_throw("fseek(SEEK_END): {}", get_error_string(errbuf));
        usize len;
        if (auto len_ = std::ftell(f); len_ >= 0)
            len = (usize)len_;
        else
            fm_throw("ftell: {}", get_error_string(errbuf));
        if (int ret = std::fseek(f, 0, SEEK_SET); ret != 0)
            fm_throw("fseek(SEEK_SET): {}", get_error_string(errbuf));
        auto buf_ = Array<char>(ValueInit, len+1);
        if (auto ret = std::fread(&buf_[0], 1, len+1, f); ret != len)
            fm_throw("fread short read: {}", get_error_string(errbuf));
        if (len <= sizeof Hash::CRC64_INITIALIZER)
            fm_throw("buffer too short, len {}", len);

        buf.data = move(buf_);
        buf.size = len;
    }

    class world w;
    auto s = binary_reader<const char*>{buf.data.begin(), buf.data.begin() + buf.size};
    auto proto = reader<false>::deserialize_header_1(s);

    if (proto >= 26) // checksum
    {
        const auto* const cksum_pos = buf.data.data() + buf.size - sizeof(u64);
        struct crc_buf {
            char buf[sizeof(u64)];
        } crc;
        Utility::copy(arrayView(cksum_pos, sizeof(u64)), crc.buf);
        auto old_state = maybe_byteswap(std::bit_cast<u64>(crc.buf));
        auto new_state = Hash::crc64_update(Hash::CRC64_INITIALIZER,
                                            buf.data.data(), buf.size - sizeof old_state);
        if (old_state != new_state)
            fm_throw("CRC64-ECMA checksum for savegame doesn't match"
                     ": 0x{:016x} vs 0x{:016x} for {}",
                     old_state, new_state, filename);
    }

    if (proto == proto_version)
    {
        struct reader<true> r{w, asset_policy};
        r.deserialize_world(s, buf, proto);
        w._current_frame = r.frame_no;
        w._game_time = r.game_time;
    }
    else
    {
        struct reader<false> r{w, asset_policy};
        r.deserialize_world(s, buf, proto);
        w._current_frame = r.frame_no;
        w._game_time = r.game_time;
    }

    //fm_assert("t o d o && false);
    return w;
}

} // namespace floormat

/*
NOLINTEND(
  *-missing-std-forward, *-avoid-const-or-ref-data-members,
  *-redundant-member-init, *-redundant-inline-specifier,
  *-rvalue-reference-param-not-moved, *-redundant-casting
)
*/
