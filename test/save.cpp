#include "app.hpp"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/object-storage.inl"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/critter.hpp"
#include "src/light.hpp"
#include "src/hole.hpp"
#include "src/ground-atlas.hpp"
#include "src/wall-atlas.hpp"
#include "src/anim-atlas.hpp"
#include "loader/loader.hpp"
#include "loader/anim-cell.hpp"
#include "loader/ground-cell.hpp"
#include "loader/wall-cell.hpp"
#include "loader/scenery-cell.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/crc64.hpp"
#include "compat/exception.inl"
#include "compat/nanosecond.inl"
#include "compat/path.hpp"
#include "compat/variant.hpp"
#include "compat/zip.hpp"
#include "serialize/binary-serializer.hpp"
#include "src/point.inl"
#include "src/anim.hpp"
#include <array>
#include <bit>
#include <cr/GrowableArray.h>
#include <cstdio>
#include <cstring>
#include <mg/Color.h>
#include <mg/Functions.h>

namespace floormat {

chunk& Test::make_test_chunk(world& w, chunk_coords_ ch)
{
    chunk& c = w[ch];
    c.mark_modified();

    auto metal2 = loader.wall_atlas("empty", loader_policy::warn);
    auto tiles  = loader.ground_atlas("tiles");
    auto door = loader.scenery("door1");
    auto table = loader.scenery("table1");
    auto control_panel = loader.scenery("control panel (wall) 1");

    for (auto k = 0u; k < TILE_COUNT; k++)
        c.set_ground(k, { tiles, variant_t(k % tiles->num_tiles()) });
    control_panel.r = rotation::W;
    constexpr auto K = TILE_MAX_DIM/2;
    c.set_wall_north({K,   K  }, { metal2, 0 });
    c.set_wall_west({K,   K  }, { metal2, 0 });
    c.set_wall_north({K,   K+1}, { metal2, 0 });
    c.set_wall_west({K+1, K  }, { metal2, 0 });
    w.make_scenery(w.make_id(), {ch, {3, 4}}, scenery_proto(table));
    w.make_scenery(w.make_id(), {ch, {K, K+1}}, scenery_proto(control_panel));
    auto L = light_proto{};
    L.color = {64, 128, 252, 201};
    L.max_distance = float{0.125};
    L.falloff = light_falloff::quadratic;
    L.enabled = false;
    w.make_object<light>(w.make_id(), {ch, {4, 1}}, L);

    const auto add_player = [&](StringView name, Vector2i coord, bool playable) {
        critter_proto cproto;
        cproto.name = name;
        cproto.playable = playable;
        auto& p = *w.make_object<critter>(w.make_id(), global_coords{ch, {coord.x(), coord.y()}}, cproto);
        p.frame = (u16)coord.x();
    };
    add_player("Player 1", {12, 11}, true); // duplicate
    add_player("Player 1", {13, 11}, true); // duplicate
    add_player("Player 2", {14, 11}, false);
    add_player("Player 3", {15, 11}, true);

    {
        auto eʹ = w.make_scenery(w.make_id(), {ch, {K+3, K+1}}, scenery_proto(door));
        fm_assert(eʹ->scenery_type() == scenery_type::door);
        auto& e = static_cast<door_scenery&>(*eʹ);
        const auto end = e.atlas->info().nframes-1;
        constexpr auto dt = Second / 60;
        fm_assert(e.frame == end);
        {   fm_assert(!e.active);
            e.activate(e.index());
            fm_assert(e.active);
            { auto index = e.index(); e.update(eʹ, index, dt); }
            fm_assert(e.frame != end);
            for (int i = 0; i < 60*3; i++)
                { auto index = e.index(); e.update(eʹ, index, dt); }
            fm_assert(e.frame == 0);
            fm_assert(!e.active);
        }
    }
    return c;
}

namespace {

// Each load makes placeholders of its own, so the same missing atlas comes back as a new pointer.
template<typename Atlas>
void match_placeholders(const bptr<Atlas>& a, bptr<Atlas>& b)
{
    if (a && b && a->is_placeholder() && b->is_placeholder() && a->name() == b->name())
        b = a;
}

void assert_chunks_equal(const chunk& a, const chunk& b)
{
    fm_assert(a.objects().size() == b.objects().size());

    for (auto i = 0uz; i < TILE_COUNT; i++)
    {
        const auto a1 = tile_proto(a[i]);
        auto b1 = tile_proto(b[i]);
        match_placeholders(a1.ground_atlas, b1.ground_atlas);
        match_placeholders(a1.wall_north_atlas, b1.wall_north_atlas);
        match_placeholders(a1.wall_west_atlas, b1.wall_west_atlas);
        fm_assert(a1 == b1);
    }

    for (const auto& [ae, be] : zip(a.objects(), b.objects()))
    {
        const auto type = ae.type();
        fm_assert(ae.type() == be.type());
        fm_assert(type < object_type::COUNT && type != object_type::none);
        switch (type)
        {
        case object_type::none:
        case object_type::COUNT:
            fm_assert(false);
        case object_type::critter: {
            const auto& e1 = static_cast<const critter&>(ae);
            const auto& e2 = static_cast<const critter&>(be);
            const auto p1 = critter_proto(e1);
            auto p2 = critter_proto(e2);
            match_placeholders(p1.atlas, p2.atlas);
            fm_assert(p1 == p2);
            break;
        }
        case object_type::scenery: {
            const auto& e1 = static_cast<const scenery&>(ae);
            const auto& e2 = static_cast<const scenery&>(be);
            const auto p1 = scenery_proto(e1);
            auto p2 = scenery_proto(e2);
            match_placeholders(p1.atlas, p2.atlas);
            fm_assert(p1 == p2);
            break;
        }
        case object_type::light: {
            const auto& e1 = static_cast<const light&>(ae);
            const auto& e2 = static_cast<const light&>(be);
            const auto p1 = light_proto(e1), p2 = light_proto(e2);
            fm_assert(p1 == p2);
            break;
        }
        case object_type::hole: {
            const auto& e1 = static_cast<const hole&>(ae);
            const auto& e2 = static_cast<const hole&>(be);
            const auto p1 = hole_proto(e1), p2 = hole_proto(e2);
            fm_assert(p1 == p2);
            break;
        }
        }
    }
}

void assert_chunks_equal(const chunk* a, const chunk* b)
{
    fm_assert(a);
    fm_assert(b);
    assert_chunks_equal(*a, *b);
}

[[nodiscard]] world reload_from_save(StringView tmp, world& w)
{
    if (Path::exists(tmp))
        Path::remove(tmp);
    w.serialize(tmp);
    return world::deserialize(tmp, loader_policy::error);
}

// The writer runs the reader's checks, so bad data has to be put into the file directly.
void write_patched(StringView path, ArrayView<const char> save, ArrayView<const char> from, ArrayView<const char> to)
{
    constexpr auto crc_size = (u32)sizeof(u64);
    fm_assert(save.size() > crc_size);
    fm_assert(from.size() == to.size());
    const auto body = (u32)save.size() - crc_size;
    auto pos = (u32)-1, hits = 0u;
    for (auto i = 0u; i + from.size() <= body; i++)
        if (std::memcmp(&save[i], from.data(), from.size()) == 0)
        {
            pos = i;
            hits++;
        }
    fm_assert(hits == 1);

    auto buf = Array<char>{NoInit, save.size()};
    std::memcpy(buf.data(), save.data(), save.size());
    std::memcpy(&buf[pos], to.data(), to.size());
    const auto crc = Serialize::maybe_byteswap(Hash::crc64_update(Hash::CRC64_INITIALIZER, buf.data(), body));
    std::memcpy(&buf[body], &crc, sizeof crc);
    fm_assert(Path::write(path, buf));
}

void write_patched(StringView path, ArrayView<const char> save, float from, u32 to)
{
    const auto from_bits = Serialize::maybe_byteswap(std::bit_cast<u32>(from));
    to = Serialize::maybe_byteswap(to);
    write_patched(path, save, {(const char*)&from_bits, sizeof from_bits}, {(const char*)&to, sizeof to});
}

std::array<char, 8> chunk_header_bytes(i16 x, i16 y, u16 z_points_above_min)
{
    constexpr auto chunk_magic = (u16)0xadde;
    const auto magic = Serialize::maybe_byteswap(chunk_magic);
    x = Serialize::maybe_byteswap(x);
    y = Serialize::maybe_byteswap(y);
    const auto z = Serialize::maybe_byteswap(z_points_above_min);
    std::array<char, 8> ret;
    static_assert(sizeof magic + sizeof x + sizeof y + sizeof z == sizeof ret);
    std::memcpy(&ret[0], &magic, sizeof magic);
    std::memcpy(&ret[2], &x, sizeof x);
    std::memcpy(&ret[4], &y, sizeof y);
    std::memcpy(&ret[6], &z, sizeof z);
    return ret;
}

void check_chunk_header_rejected(StringView path, ArrayView<const char> save,
                                 const std::array<char, 8>& from, const std::array<char, 8>& to)
{
    write_patched(path, save, {from.data(), from.size()}, {to.data(), to.size()});
    bool caught = false;
    try { (void)world::deserialize(path, loader_policy::error); }
    catch (const floormat::exception&) { caught = true; }
    fm_assert(caught);
}

template<typename T>
void check_nan_rejected(StringView path, ArrayView<const char> save, object_id id, const float T::* field,
                        float value)
{
    // A valid edit must load, so the NaN load can only fail on the value.
    const auto other = value * 2;
    write_patched(path, save, value, std::bit_cast<u32>(other));
    auto w = world::deserialize(path, loader_policy::error);
    const auto obj = w.find_object<T>(id);
    fm_assert(obj);
    fm_assert((*obj).*field == other);

    // Release builds assume no NaN, and clang compiles quiet_NaN() here to 0.
    constexpr u32 nan_bits = 0x7fc00000;
    write_patched(path, save, value, nan_bits);
    bool caught = false;
    try { (void)world::deserialize(path, loader_policy::error); }
    catch (const floormat::exception&) { caught = true; }
    fm_assert(caught);
}

void run(StringView input, StringView tmp)
{
    if (Path::exists(tmp))
        Path::remove(tmp);
    chunk_coords_ coord{};
    world w;
    if (input)
        w = world::deserialize(input, loader_policy::ignore);
    else
    {
        coord = {1, 1, 0};
        w = world();
        auto& c = Test::make_test_chunk(w, coord);
        fm_assert(!c.empty(true));
    }
    w.serialize(tmp);
    auto w2 = world::deserialize(tmp, loader_policy::ignore);
    auto& c2 = w2[coord];
    fm_assert(!c2.empty(true));
    assert_chunks_equal(w[coord], c2);
    w.chunk_table_prepare_frame();
    w2.chunk_table_prepare_frame();
}

void test_save_1()
{
    const auto tmp_filename = "test/test-save1.dat"_s;

    run({}, tmp_filename);
}

void test_save_2()
{
    const auto tmp_filename = "test/test-save2.dat"_s;
    const auto dir = "test/save/"_s;
    using LF = Path::ListFlag;
    auto files = Path::list(dir, LF::SkipDirectories|LF::SkipSpecial|LF::SkipDotAndDotDot);
    fm_assert(files);
    for (const StringView file : *files)
    {
        fm_assert(file.hasSuffix(".dat"_s));
        auto path = Path::join(dir, file);
        run(path, tmp_filename);
    }
}

void test_save_objs()
{
    const auto tmp = "test/test-save-objs.dat"_s;

    // todo! test all object and scenery types!

    {   // --- counter ---
        auto w = world();

        const auto ctr = w.object_counter();
        const auto ctrʹ  = ctr + 364;
        fm_assert(ctrʹ > ctr);
        fm_assert(ctrʹ + 2 > ctr);
        w.set_object_counter(ctrʹ);
        (void)w.make_id(); (void)w.make_id();
        const auto ctrʹʹ = w.object_counter();
        fm_assert(ctrʹʹ == ctrʹ + 2);

        auto w2 = reload_from_save(tmp, w);
        const auto ctrʹʹʹ = w2.object_counter();
        fm_assert(ctrʹʹʹ == ctrʹʹ);
    }

    {   // --- counter at the object table's limit ---
        constexpr object_id max_id = (object_id{1} << object_table::key_bits) - 1;
        auto w = world();
        w.set_object_counter(max_id);
        auto w2 = reload_from_save(tmp, w);
        fm_assert(w2.object_counter() == max_id);

        w.set_object_counter(max_id + 1);
        bool caught = false;
        try { (void)reload_from_save(tmp, w); }
        catch (const floormat::exception&) { caught = true; }
        fm_assert(caught);
    }

    {   // --- frame number and game time ---
        auto w = world();
        for (auto i = 0u; i < 3; i++)
            (void)w.increment_frame_no();
        constexpr auto game_time = Ns{0x0123456789abcdefull};
        w.advance_game_time(game_time);
        auto w2 = reload_from_save(tmp, w);
        fm_assert(w2.frame_no() == 4);
        fm_assert(w2.game_time() == game_time);
    }

    {   // --- frame number and game time from before proto 32 ---
        const auto path = "test/save/proto-30-offset-frac.dat"_s;
        auto w = world::deserialize(path, loader_policy::ignore);
        fm_assert(w.frame_no() == 1);
        fm_assert(w.game_time() == Ns{});
    }

    {   // ---  critter ---
        auto w = world();
        critter_proto p;
        p.atlas        = loader.anim_atlas("npc-walk", loader.ANIM_PATH);
        p.offset       = Vector2b{-1, 2};
        p.bbox_offset  = Vector2b{3, -4};
        p.bbox_size    = Vector2ub{129, 255};
        p.delta        = u32{65638};
        p.frame        = u16{9};
        p.type         = object_type::critter;
        p.r            = rotation::SE;
        p.pass         = pass_mode::see_through;
        p.name         = "foo 123"_s;
        p.speed        = 0.25f;
        p.playable     = true;

        constexpr auto ch = chunk_coords_{512, -768, 0};
        constexpr auto coord = global_coords{ch, {1, 15}};
        constexpr auto anim_progress = u32{44'432};

        const auto objʹ = w.make_object<critter>(w.make_id(), coord, p);
        fm_assert(objʹ);
        const auto& obj = *objʹ;
        const_cast<u32&>(obj.anim_progress) = anim_progress;
        auto w2 = reload_from_save(tmp, w);
        const auto& obj2ʹ = w2.find_object<critter>(obj.id);
        fm_assert(obj2ʹ);
        const auto& obj2 = *obj2ʹ;
        fm_assert(p.name == obj2.name);
        fm_assert(p.frame == obj2.frame);
        fm_assert(p.speed == obj2.speed);
        fm_assert(obj2.anim_progress == anim_progress);

        assert_chunks_equal(w.at(ch), w2.at(ch));
    }
    {
        // ---  light ---
        auto w = world();
        light_proto p;
        p.max_distance = 42;
        p.color = Color4ub{1, 2, 3, 4};
        p.falloff = light_falloff::quadratic;
        p.enabled = false;
        p.frame = 0;
        p.offset = {1, 2};
        p.bbox_size = {3, 2};
        p.delta = 5;
        p.pass = pass_mode::see_through;

        constexpr auto ch = chunk_coords_{ 1, -2, 0};
        constexpr auto coord = global_coords{ch, {6, 5}};

        const auto id = w.make_id();
        const auto objʹ = w.make_object<light>(id, coord, p);
        auto w2 = reload_from_save(tmp, w);
        const auto& obj2ʹ = w2.find_object<light>(id);
        fm_assert(obj2ʹ);
        const auto& obj2 = *obj2ʹ;
        fm_assert(p.max_distance == obj2.max_distance);
        fm_assert(p.color == obj2.color);
        fm_assert(p.falloff == obj2.falloff);
        fm_assert(p.enabled == obj2.enabled);
        assert_chunks_equal(w.at(ch), w2.at(ch));
        //const auto obj3 = w.find_object<generic_scenery>(id); // must fail
    }

    {
        // ---  scenery ---
        auto w = world();
        scenery_proto p;
        p.atlas = loader.invalid_scenery_atlas().proto->atlas;
        p.subtype = generic_scenery_proto{};
        constexpr auto ch = chunk_coords_{-3,  4, 0};
        constexpr auto coord = global_coords{ch, { 3, 4}};
        const auto id = w.make_id();
        const auto objʹ = w.make_scenery(id, coord, move(p));
        const auto obj = static_pointer_cast<generic_scenery>(objʹ);
        const auto obj2 = w.find_object<generic_scenery>(id);
        //const auto obj3 = w.find_object<door_scenery>(id); // must fail
        fm_assert(obj == obj2);
    }

    {   // --- z offset ---
        auto w = world();
        constexpr auto ch = chunk_coords_{-1, 2, chunk_z_min};
        auto table = scenery_proto(loader.scenery("table1"));
        table.offset = {-27, 23};
        table.z_offset = tile_size_z - 1;
        const auto table_id = w.make_id();
        (void)w.make_scenery(table_id, {ch, {2, 3}}, move(table));
        light_proto lp;
        lp.z_offset = 37;
        const auto light_id = w.make_id();
        (void)w.make_object<light>(light_id, global_coords{ch, {5, 6}}, lp);

        auto w2 = reload_from_save(tmp, w);
        fm_assert(w2.find_object(table_id)->position() == point{ch, {2, 3}, {-27, 23}, tile_size_z - 1});
        fm_assert(w2.find_object(light_id)->position() == point{ch, {5, 6}, {}, 37});
        assert_chunks_equal(w.at(ch), w2.at(ch));

        // The object header holds offset, then z_offset.
        // A valid edit must load, so the last load can only fail on z_offset.
        const auto patched = "test/test-save-objs-patched.dat"_s;
        const auto save = Path::read(tmp);
        fm_assert(save);
        constexpr char from[] = { (char)-27, 23, (char)(tile_size_z - 1) };
        constexpr char valid[] = { (char)-27, 23, (char)(tile_size_z - 2) };
        constexpr char out_of_range[] = { (char)-27, 23, (char)tile_size_z };
        write_patched(patched, *save, from, valid);
        auto w3 = world::deserialize(patched, loader_policy::error);
        fm_assert(w3.find_object(table_id)->z_offset == tile_size_z - 2);
        write_patched(patched, *save, from, out_of_range);
        bool caught = false;
        try { (void)world::deserialize(patched, loader_policy::error); }
        catch (const floormat::exception&) { caught = true; }
        fm_assert(caught);
    }

#if 0
    constexpr auto coord = global_coords{{ 5, -6, 0}, { 4, 7}};
    constexpr auto coord = global_coords{{-7,  8, 0}, { 9, 1}};
    constexpr auto coord = global_coords{{ 9,  0, 0}, {15, 0}};
#endif
}

void test_save_nan()
{
    const auto tmp = "test/test-save-nan.dat"_s;
    const auto patched = "test/test-save-nan-patched.dat"_s;
    constexpr auto ch = chunk_coords_{-5, 6, 0};

    auto w = world();
    critter_proto cp;
    cp.name = "test"_s;
    cp.speed = 1.7182817f;
    cp.anim_speed = 3.1415927f;
    cp.light_coefficient = 1.4142135f;
    const auto cid = w.make_id();
    w.make_object<critter>(cid, {ch, {2, 3}}, cp);
    light_proto lp;
    lp.max_distance = 2.7182817f;
    lp.radius = 7.389056f;
    const auto lid = w.make_id();
    w.make_object<light>(lid, {ch, {4, 5}}, lp);
    w.serialize(tmp);
    const auto save = Path::read(tmp);
    fm_assert(save);

    check_nan_rejected(patched, *save, cid, &critter::speed, cp.speed);
    check_nan_rejected(patched, *save, cid, &critter::anim_speed, cp.anim_speed);
    check_nan_rejected(patched, *save, cid, &critter::light_coefficient, *cp.light_coefficient);
    check_nan_rejected(patched, *save, lid, &light::max_distance, lp.max_distance);
    check_nan_rejected(patched, *save, lid, &light::radius, lp.radius);
}

void test_save_light_coefficient()
{
    const auto tmp = "test/test-save-light-coefficient.dat"_s;
    const auto patched = "test/test-save-light-coefficient-patched.dat"_s;
    constexpr auto ch = chunk_coords_{3, -7, 0};
    constexpr float critter_value = 7.3890561f;

    auto w = world();
    auto table = scenery_proto(loader.scenery("table1")), door = scenery_proto(loader.scenery("door1"));
    table.light_coefficient = 0.f;
    door.light_coefficient = max_light_coefficient;
    critter_proto cp;
    cp.name = "test"_s;
    cp.light_coefficient = critter_value;
    const auto table_id = w.make_id(), door_id = w.make_id(), critter_id = w.make_id();
    w.make_scenery(table_id, {ch, {2, 5}}, move(table));
    w.make_scenery(door_id, {ch, {7, 11}}, move(door));
    w.make_object<critter>(critter_id, {ch, {13, 3}}, cp);

    auto w2 = reload_from_save(tmp, w);
    fm_assert_equal(0.f, w2.find_object(table_id)->light_coefficient);
    fm_assert_equal(max_light_coefficient, w2.find_object(door_id)->light_coefficient);
    fm_assert_equal(critter_value, w2.find_object(critter_id)->light_coefficient);

    const auto save = Path::read(tmp);
    fm_assert(save);
    for (float out_of_range : { -.125f, max_light_coefficient + .125f })
    {
        write_patched(patched, *save, critter_value, std::bit_cast<u32>(out_of_range));
        bool caught = false;
        try { (void)world::deserialize(patched, loader_policy::error); }
        catch (const floormat::exception&) { caught = true; }
        fm_assert(caught);
    }

    auto old = world::deserialize("test/save/proto-31-door-mid-swing.dat"_s, loader_policy::error);
    u32 count = 0;
    for (auto& c : old.chunks())
        for (const auto& e : c.objects())
        {
            fm_assert_equal(e->atlas->info().light_coefficient, e->light_coefficient);
            count++;
        }
    fm_assert(count > 0);
}

// Each critter is named after the offset_frac and delta it was saved with. Returns how many ns its
// delta is from that pair converted at its atlas's fps.
double offset_frac_error(const critter& C)
{
    u32 offset_frac, delta;
    fm_assert(std::sscanf(C.name.data(), "offset_frac=%u delta=%u", &offset_frac, &delta) == 2);
    // delta counted (u32)-1 per second. offset_frac is path length × 32768, and a
    // pixel of path cost a frame.
    const auto expected = delta * 1e9 / double(u32(-1))
                        + offset_frac * 1e9 / (32768 * double(C.atlas->info().fps));
    return Math::abs(double(C.delta) - expected);
}

void check_offset_frac(StringView name, u16 expected_proto, u32 expected_count)
{
    constexpr auto magic = ".floormat.save"_s;
    const auto path = Path::join("test/save"_s, name);
    const auto file = Path::read(path);
    fm_assert(file && file->size() > magic.size() + sizeof(u16));
    u16 proto;
    std::memcpy(&proto, file->data() + magic.size(), sizeof proto);
    fm_assert(Serialize::maybe_byteswap(proto) == expected_proto);

    auto w = world::deserialize(path, loader_policy::ignore);
    u32 count = 0;
    double max_err = 0;
    for (auto& c : w.chunks())
        c.objects().visit<critter>([&](critter& C) {
            max_err = Math::max(max_err, offset_frac_error(C));
            count++;
        });
    fm_assert(count == expected_count);
    fm_assert(max_err < 5);
}

// The proto 29 save is quicksave.dat plus 24 critters, the proto 30 one 24 critters facing N.
void test_save_offset_frac()
{
    check_offset_frac("proto-29-offset-frac.dat"_s, 29, 25);
    check_offset_frac("proto-30-offset-frac.dat"_s, 30, 24);
}

void check_missing_atlas(StringView name, u32 expected_count)
{
    const auto path = Path::join("test/save"_s, name);
    const auto patched = "test/test-save-missing-atlas.dat"_s;
    const auto file = Path::read(path);
    fm_assert(file);
    constexpr auto from = "anim/npc-walk"_s, to = "anim/npc-gone"_s, loaded_name = "art/anim/npc-gone"_s;
    write_patched(patched, *file, {from.data(), from.size()}, {to.data(), to.size()});

    auto w = world::deserialize(patched, loader_policy::ignore);
    u32 count = 0;
    double max_err = 0;
    for (auto& c : w.chunks())
        c.objects().visit<critter>([&](critter& C) {
            fm_assert(C.atlas->name() == loaded_name);
            fm_assert(C.atlas->is_placeholder());
            fm_assert(C.atlas->info().fps == 30);
            fm_assert(C.frame == 0);
            // quicksave.dat's player was saved facing SE on frame 23.
            if (C.playable)
                fm_assert(C.r == rotation::SE);
            max_err = Math::max(max_err, offset_frac_error(C));
            count++;
        });
    fm_assert(count == expected_count);
    fm_assert(max_err < 5);

    const auto resaved = "test/test-save-missing-atlas-2.dat"_s;
    if (Path::exists(resaved))
        Path::remove(resaved);
    w.serialize(resaved);
    auto w2 = world::deserialize(resaved, loader_policy::ignore);
    count = 0;
    for (auto& c : w2.chunks())
        c.objects().visit<critter>([&](critter& C) {
            fm_assert(C.atlas->name() == loaded_name);
            fm_assert(C.atlas->is_placeholder());
            fm_assert(C.atlas->info().fps == 30);
            count++;
        });
    fm_assert(count == expected_count);
    fm_assert(loader.anim_atlas(loaded_name, {}, loader_policy::ignore) == loader.invalid_anim_atlas().atlas);
}

void test_save_missing_atlas()
{
    check_missing_atlas("proto-29-offset-frac.dat"_s, 25);
    check_missing_atlas("proto-30-offset-frac.dat"_s, 24);
}

void test_save_missing_tile_atlas()
{
    const auto tmp = "test/test-save-missing-tile-atlas.dat"_s;
    const auto patched = "test/test-save-missing-tile-atlas-2.dat"_s;
    const auto resaved = "test/test-save-missing-tile-atlas-3.dat"_s;
    constexpr auto ground_from = "tiles"_s, ground_to = "gone1"_s;
    constexpr auto wall_from = "test1"_s, wall_to = "gone2"_s;
    constexpr auto ch = chunk_coords_{2, -3, 0};
    constexpr auto pos = local_coords{4, 5};

    const auto& ground = loader.ground_atlas(ground_from);
    const auto variant = variant_t(ground->num_tiles() - 1);
    fm_assert(variant > 0);
    {
        auto w = world();
        auto& c = w[ch];
        c.mark_modified();
        c.set_ground(pos, { ground, variant });
        c.set_wall_north(pos, { loader.wall_atlas(wall_from), 0 });
        c.set_wall_west(pos, { loader.wall_atlas(wall_from), 0 });
        if (Path::exists(tmp))
            Path::remove(tmp);
        w.serialize(tmp);
    }
    auto save = Path::read(tmp);
    fm_assert(save);
    write_patched(patched, *save, {ground_from.data(), ground_from.size()}, {ground_to.data(), ground_to.size()});
    save = Path::read(patched);
    fm_assert(save);
    write_patched(patched, *save, {wall_from.data(), wall_from.size()}, {wall_to.data(), wall_to.size()});

    const auto check = [&](world& w) {
        auto t = w[ch][pos];
        const auto G = t.ground_atlas();
        fm_assert(G->name() == ground_to);
        fm_assert(G->is_placeholder());
        fm_assert(t.ground().variant == variant);
        const auto N = t.wall_north_atlas(), W = t.wall_west_atlas();
        fm_assert(N->name() == wall_to);
        fm_assert(N->is_placeholder());
        fm_assert(N == W);
    };

    auto w = world::deserialize(patched, loader_policy::ignore);
    check(w);
    if (Path::exists(resaved))
        Path::remove(resaved);
    w.serialize(resaved);
    auto w2 = world::deserialize(resaved, loader_policy::ignore);
    check(w2);
    fm_assert(loader.ground_atlas(ground_to, loader_policy::ignore) == loader.invalid_ground_atlas().atlas);
    fm_assert(loader.wall_atlas(wall_to, loader_policy::ignore) == loader.invalid_wall_atlas().atlas);
}

// `name` with its last four characters replaced, so that write_patched() can swap one for the other.
String missing_name(StringView name)
{
    constexpr auto suffix = "gone"_s;
    fm_assert(name.size() > suffix.size());
    auto ret = String{name};
    for (u32 i = 0; i < suffix.size(); i++)
        ret[ret.size() - suffix.size() + i] = suffix[i];
    fm_assert(ret != name);
    return ret;
}

void test_save_missing_door_atlas()
{
    const auto tmp = "test/test-save-missing-door-atlas.dat"_s;
    const auto patched = "test/test-save-missing-door-atlas-2.dat"_s;
    const auto resaved = "test/test-save-missing-door-atlas-3.dat"_s;
    constexpr auto ch = chunk_coords_{2, -3, 0};
    constexpr auto closed_pos = local_coords{4, 5}, open_pos = local_coords{6, 5}, table_pos = local_coords{8, 5};

    const auto& door_proto = loader.scenery("door1");
    const auto door_from = String{door_proto.atlas->name()};
    const auto table_from = String{loader.scenery("table1").atlas->name()};
    const auto door_to = missing_name(door_from), table_to = missing_name(table_from);
    object_id closed_id = 0, open_id = 0, table_id = 0;
    {
        auto w = world();
        w[ch].mark_modified();
        auto closed = door_proto, open = door_proto;
        closed.frame = u16(door_proto.atlas->info().nframes - 1);
        closed.pass = pass_mode::blocked;
        open.frame = 0;
        open.pass = pass_mode::pass;
        closed_id = w.make_id();
        open_id = w.make_id();
        table_id = w.make_id();
        w.make_scenery(closed_id, {ch, closed_pos}, move(closed));
        w.make_scenery(open_id, {ch, open_pos}, move(open));
        w.make_scenery(table_id, {ch, table_pos}, scenery_proto(loader.scenery("table1")));
        if (Path::exists(tmp))
            Path::remove(tmp);
        w.serialize(tmp);
    }
    auto save = Path::read(tmp);
    fm_assert(save);
    write_patched(patched, *save, {door_from.data(), door_from.size()}, {door_to.data(), door_to.size()});
    save = Path::read(patched);
    fm_assert(save);
    write_patched(patched, *save, {table_from.data(), table_from.size()}, {table_to.data(), table_to.size()});

    const auto check = [&](world& w) {
        const auto check_door = [&](object_id id, u16 frame, pass_mode pass) {
            const auto d = w.find_object<door_scenery>(id);
            fm_assert(d);
            fm_assert(d->atlas->name() == door_to);
            fm_assert(d->atlas->is_placeholder());
            fm_assert(d->atlas->info().fps == 30);
            fm_assert(d->atlas->info().nframes == 2);
            fm_assert(d->frame == frame);
            fm_assert(d->pass == pass);
            fm_assert(d->is_dynamic());
        };
        check_door(closed_id, 1, pass_mode::blocked);
        check_door(open_id, 0, pass_mode::pass);
        const auto t = w.find_object<generic_scenery>(table_id);
        fm_assert(t);
        fm_assert(t->atlas->name() == table_to);
        fm_assert(t->atlas->is_placeholder());
        fm_assert(t->atlas->info().fps == 0);
        fm_assert(t->atlas->info().nframes == 1);
        fm_assert(t->frame == 0);
        fm_assert(!t->is_dynamic());
    };

    auto w = world::deserialize(patched, loader_policy::ignore);
    check(w);
    if (Path::exists(resaved))
        Path::remove(resaved);
    w.serialize(resaved);
    auto w2 = world::deserialize(resaved, loader_policy::ignore);
    check(w2);
    fm_assert(loader.anim_atlas(door_to, {}, loader_policy::ignore) == loader.invalid_anim_atlas().atlas);

    {
        const auto restored = "test/test-save-missing-door-atlas-4.dat"_s;
        const auto last = u16(door_proto.atlas->info().nframes - 1);
        fm_assert(last > 1);
        auto bytes = Path::read(resaved);
        fm_assert(bytes);
        write_patched(restored, *bytes, {door_to.data(), door_to.size()}, {door_from.data(), door_from.size()});
        bytes = Path::read(restored);
        fm_assert(bytes);
        write_patched(restored, *bytes, {table_to.data(), table_to.size()}, {table_from.data(), table_from.size()});
        auto w3 = world::deserialize(restored, loader_policy::error);

        const auto swing = [&](object_id id, u16 from, u16 to, pass_mode from_pass, pass_mode to_pass) {
            const auto obj = w3.find_object(id);
            const auto d = w3.find_object<door_scenery>(id);
            fm_assert(d);
            fm_assert(!d->atlas->is_placeholder());
            fm_assert(d->atlas->name() == door_from);
            fm_assert(d->frame == from && d->pass == from_pass && !d->active);
            auto index = d->index();
            fm_assert(d->activate(index));
            for (u32 i = 0; d->active; i++)
            {
                fm_assert(i < 10);
                d->update(obj, index, Second);
            }
            fm_assert(d->frame == to && d->pass == to_pass);
        };
        swing(closed_id, last, 0, pass_mode::blocked, pass_mode::pass);
        swing(open_id, 0, last, pass_mode::pass, pass_mode::blocked);
    }

    const auto toggle =[&](object_id id, u16 frame, pass_mode pass) {
        const auto obj = w.find_object(id);
        const auto d = w.find_object<door_scenery>(id);
        auto index = d->index();
        fm_assert(d->activate(index));
        d->update(obj, index, Second);
        fm_assert(d->frame == frame && d->pass == pass && !d->active);
    };
    toggle(closed_id, 0, pass_mode::pass);
    toggle(open_id, 1, pass_mode::blocked);
}

// The save holds two door1 doors on their middle frame, closing at tile {4, 5} and opening at {6, 5}.
void test_save_door_mid_swing()
{
    constexpr auto dt = Second / 60;
    const auto path = "test/save/proto-31-door-mid-swing.dat"_s;
    auto w = world::deserialize(path, loader_policy::error);
    object_id closing_id = 0, opening_id = 0;
    u32 count = 0;
    for (auto& c : w.chunks())
        c.objects().visit<door_scenery>([&](door_scenery& d) {
            if (d.coord.local() == local_coords{4, 5})
                closing_id = d.id;
            else if (d.coord.local() == local_coords{6, 5})
                opening_id = d.id;
            count++;
        });
    fm_assert(count == 2 && closing_id && opening_id);

    const auto swing = [&](object_id id, bool closing) {
        const auto obj = w.find_object(id);
        const auto d = w.find_object<door_scenery>(id);
        fm_assert(d);
        const auto nframes = d->atlas->info().nframes;
        fm_assert(nframes > 2);
        fm_assert(d->frame == nframes/2 && d->active && d->closing == closing);
        auto index = d->index();
        for (int i = 0; i < 60*5; i++)
            d->update(obj, index, dt);
        if (closing)
            fm_assert(d->frame == nframes-1 && d->pass == pass_mode::blocked);
        else
            fm_assert(d->frame == 0 && d->pass == pass_mode::pass);
        fm_assert(!d->active);
    };
    swing(closing_id, true);
    swing(opening_id, false);
}

constexpr StringView old_scenery_names[] = { "table1"_s, "door1"_s, "control panel (wall) 1"_s };

[[nodiscard]] world load_old_save(StringView path, ArrayView<const char> bytes)
{
    constexpr auto magic = ".floormat.save"_s;
    fm_assert(bytes.size() > magic.size() + sizeof(u16));
    u16 proto;
    std::memcpy(&proto, bytes.data() + magic.size(), sizeof proto);
    fm_assert(Serialize::maybe_byteswap(proto) == 19);
    if (Path::exists(path))
        Path::remove(path);
    fm_assert(Path::write(path, bytes));
    return world::deserialize(path, loader_policy::ignore);
}

void replace_once(Array<char>& buf, StringView from, StringView to)
{
    fm_assert(from.size() == to.size());
    auto pos = (u32)-1, hits = 0u;
    for (auto i = 0u; i + from.size() <= buf.size(); i++)
        if (std::memcmp(&buf[i], from.data(), from.size()) == 0)
        {
            pos = i;
            hits++;
        }
    fm_assert(hits == 1);
    std::memcpy(&buf[pos], to.data(), to.size());
}

void assert_worlds_equal(world& a, world& b)
{
    fm_assert(a.size() == b.size());
    for (auto& c : a.chunks())
        assert_chunks_equal(&c, b.at(c.coord()));
    fm_assert(a.object_counter() == b.object_counter());
}

struct old_critter
{
    chunk_coords_ ch;
    Vector2b offset, bbox_offset;
    Vector2ub bbox_size;
    rotation r;
    u16 frame;
    pass_mode pass;
    bool playable;
    StringView name;
};

constexpr old_critter old_critters[] = {
    { {-1,  0, 0}, {  0,  0}, { 0,  0}, {64, 64}, rotation::N,   0, pass_mode::blocked,     true,  "Player"_s },
    { { 2, -1, 0}, { -7, 13}, { 3, -5}, {30, 46}, rotation::SE,  5, pass_mode::blocked,     false, "npc 2"_s  },
    { {-2, -3, 0}, { 11, -3}, {-2,  0}, {22, 22}, rotation::W,  17, pass_mode::see_through, true,  "npc 3"_s  },
    { { 0,  1, 1}, {-19,  7}, { 0,  0}, {64, 64}, rotation::NW,  2, pass_mode::blocked,     false, "npc 4"_s  },
    { { 3,  3, 0}, {  5, 29}, { 0,  6}, {38, 26}, rotation::S,  59, pass_mode::blocked,     true,  "npc 5"_s  },
};

struct old_world
{
    world w;
    Array<object_id> critters;
};

old_world make_old_world()
{
    old_world ret;
    auto& w = ret.w;
    (void)Test::make_test_chunk(w, {1, 1, 0});

    constexpr auto ch = chunk_coords_{-1, -1, 0};
    auto& c = w[ch];
    c.mark_modified();
    const auto& tiles = loader.ground_atlas("tiles");
    const auto& texel = loader.ground_atlas("texel");
    const auto wall = loader.wall_atlas("test1");
    c.set_ground(0, { tiles, 3 });
    c.set_ground(1, { texel, 1 });
    c.set_ground(7, { tiles, 37 });
    c.set_wall_north(7, { wall, 0 });
    c.set_ground(200, { texel, 2 });
    c.set_wall_west(200, { wall, 0 });
    c.set_wall_north(201, { wall, 0 });
    c.set_wall_west(201, { wall, 0 });
    c.set_ground(255, { tiles, 11 });

    {
        const auto eʹ = w.make_scenery(w.make_id(), {ch, {5, 9}}, scenery_proto(loader.scenery("door1")));
        auto& e = static_cast<door_scenery&>(*eʹ);
        auto index = e.index();
        fm_assert(e.activate(index));
        for (auto i = 0u; i < 7; i++)
            e.update(eʹ, index, Second / 60);
        fm_assert(e.active);
        e.delta = object::ns_to_delta(object::fraction_to_ns(1543u * 65536u));
    }
    {
        auto table = scenery_proto(loader.scenery("table1"));
        table.offset = {-9, 4};
        table.bbox_offset = {3, -7};
        table.bbox_size = {46, 22};
        auto* sub = table.subtype.get_if<generic_scenery_proto>();
        fm_assert(sub);
        sub->interactive = true;
        w.make_scenery(w.make_id(), {ch, {11, 3}}, move(table));
    }
    {
        auto panel = scenery_proto(loader.scenery("control panel (wall) 1"));
        panel.r = rotation::W;
        panel.offset = {5, -11};
        w.make_scenery(w.make_id(), {ch, {2, 13}}, move(panel));
    }
    {
        light_proto L;
        L.max_distance = 2.375f;
        L.color = {13, 47, 211, 97};
        L.falloff = light_falloff::linear;
        L.pass = pass_mode::blocked;
        L.offset = {-3, 5};
        L.bbox_offset = {1, -2};
        L.bbox_size = {6, 10};
        w.make_object<light>(w.make_id(), {ch, {9, 9}}, L);
    }

    arrayReserve(ret.critters, std::size(old_critters));
    for (const auto& x : old_critters)
    {
        w[x.ch].mark_modified();
        critter_proto p;
        p.name = x.name;
        p.offset = x.offset;
        p.bbox_offset = x.bbox_offset;
        p.bbox_size = x.bbox_size;
        p.r = x.r;
        p.frame = x.frame;
        p.pass = x.pass;
        p.playable = x.playable;
        const auto C = w.make_object<critter>(w.make_id(), {x.ch, {8, 8}}, move(p));
        arrayAppend(ret.critters, C->id);
    }
    return ret;
}

constexpr Vector2i rotation_dirs[] = { {0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1} };

struct arrow_keys { bool L, R, U, D; };

constexpr arrow_keys rotation_keys[] = {
    {false, true,  true,  false},
    {false, true,  false, false},
    {false, true,  false, true },
    {false, false, false, true },
    {true,  false, false, true },
    {true,  false, false, false},
    {true,  false, true,  false},
    {false, false, true,  false},
};

void turn_and_walk(world& gt, world& ld, object_id id)
{
    const auto A = gt.find_object<critter>(id), B = ld.find_object<critter>(id);
    fm_assert(A && B);
    const auto same = [&] {
        fm_assert(A->position() == B->position());
        fm_assert(critter_proto(*A) == critter_proto(*B));
    };
    same();

    const auto saved_r = B->r;
    for (auto k = 1u; k <= (u32)rotation_COUNT; k++)
    {
        const auto r = rotation((u32(saved_r) + k) % (u32)rotation_COUNT);
        fm_assert(B->can_rotate(r));
        auto ia = A->index(), ib = B->index();
        A->rotate(ia, r);
        B->rotate(ib, r);
        fm_assert(B->r == r);
        same();
    }

    const auto fps = (i32)B->atlas->info().fps;
    fm_assert(fps > 0);
    const auto walked = [&](u32 k, Vector2i d) {
        same();
        fm_assert(B->r == rotation(k));
        fm_assert(Math::sign(d) == rotation_dirs[k]);
        fm_assert(Math::abs(d).max() >= fps * 2 / 3);
        fm_assert(B->frame < B->atlas->group(B->r).frames.size());
    };
    for (auto k = 0u; k < (u32)rotation_COUNT; k++)
    {
        const auto from = B->position();
        auto ia = A->index(), ib = B->index();
        A->update_movement(ia, Second, rotation(k));
        B->update_movement(ib, Second, rotation(k));
        walked(k, B->position() - from);
    }

    if (!B->playable)
        return;
    const auto pa = gt.find_object(id), pb = ld.find_object(id);
    for (auto k = 0u; k < (u32)rotation_COUNT; k++)
    {
        const auto [L, R, U, D] = rotation_keys[k];
        const auto from = B->position();
        A->set_keys(L, R, U, D);
        B->set_keys(L, R, U, D);
        auto ia = A->index(), ib = B->index();
        A->update(pa, ia, Second);
        B->update(pb, ib, Second);
        walked(k, B->position() - from);
    }
}

void test_save_old_proto()
{
    const auto path = "test/test-save-old-proto.dat"_s;
    const auto resaved = "test/test-save-old-proto-2.dat"_s;
    auto [w, critters] = make_old_world();
    const auto bytes = Test::write_old_savegame(w, old_scenery_names);
    auto w2 = load_old_save(path, bytes);
    assert_worlds_equal(w, w2);
    auto w3 = reload_from_save(resaved, w2);
    assert_worlds_equal(w, w3);

    w.init_scripts();
    w2.init_scripts();
    for (const auto id : critters)
        turn_and_walk(w, w2, id);
    w.finish_scripts();
    w2.finish_scripts();
}

void test_save_old_missing_tile_atlas()
{
    const auto path = "test/test-save-old-missing-tile-atlas.dat"_s;
    const auto resaved = "test/test-save-old-missing-tile-atlas-2.dat"_s;
    constexpr auto ch = chunk_coords_{-3, 2, 0};
    constexpr auto pos1 = local_coords{4, 5}, pos2 = local_coords{9, 2}, pos3 = local_coords{13, 11};
    const auto& tiles = loader.ground_atlas("tiles");
    const auto& texel = loader.ground_atlas("texel");
    const auto tiles_variant = variant_t(tiles->num_tiles() - 1), texel_variant = variant_t(texel->num_tiles() - 2);
    fm_assert(tiles_variant > 0 && texel_variant > 0);

    auto w = world();
    auto& c = w[ch];
    c.mark_modified();
    c.set_ground(pos1, { tiles, tiles_variant });
    c.set_wall_north(pos1, { loader.wall_atlas("test1"), 0 });
    c.set_wall_west(pos1, { loader.wall_atlas("test1"), 0 });
    c.set_ground(pos2, { tiles, 0 });
    c.set_ground(pos3, { texel, texel_variant });
    auto bytes = Test::write_old_savegame(w, {});
    replace_once(bytes, "tiles"_s, "gone1"_s);
    replace_once(bytes, "texel"_s, "gone3"_s);
    replace_once(bytes, "test1"_s, "gone2"_s);

    const auto check = [&](world& w) {
        auto t1 = w[ch][pos1], t2 = w[ch][pos2], t3 = w[ch][pos3];
        const auto G1 = t1.ground_atlas(), G3 = t3.ground_atlas();
        fm_assert(G1->name() == "gone1"_s && G1->is_placeholder());
        fm_assert(t1.ground().variant == tiles_variant);
        fm_assert(t2.ground_atlas() == G1 && t2.ground().variant == 0);
        fm_assert(G3->name() == "gone3"_s && G3->is_placeholder());
        fm_assert(t3.ground().variant == texel_variant);
        const auto N = t1.wall_north_atlas(), W = t1.wall_west_atlas();
        fm_assert(N->name() == "gone2"_s && N->is_placeholder());
        fm_assert(N == W);
    };
    auto w2 = load_old_save(path, bytes);
    check(w2);
    if (Path::exists(resaved))
        Path::remove(resaved);
    w2.serialize(resaved);
    auto w3 = world::deserialize(resaved, loader_policy::ignore);
    check(w3);
    fm_assert(loader.ground_atlas("gone1"_s, loader_policy::ignore) == loader.invalid_ground_atlas().atlas);
    fm_assert(loader.wall_atlas("gone2"_s, loader_policy::ignore) == loader.invalid_wall_atlas().atlas);
}

void test_save_coord_extremes()
{
    const auto tmp = "test/test-save-coord-extremes.dat"_s;
    // test_save_2 needs chunk {0, 0, 0} in every fixture.
    const chunk_coords_ coords[] = {
        {0, 0, 0}, {0, 0, chunk_z_max}, {0, 0, chunk_z_min},
        {chunk_xy_max, chunk_xy_max, 0}, {chunk_xy_min, chunk_xy_min, 0},
    };
    world w;
    for (auto ch : coords)
        (void)Test::make_test_chunk(w, ch);
    auto w2 = reload_from_save(tmp, w);
    for (auto ch : coords)
        assert_chunks_equal(w.at(ch), w2.at(ch));
    fm_assert(w2.has_chunks_at_z(chunk_z_min) && w2.has_chunks_at_z(chunk_z_max));
    w2.chunk_table_prepare_frame();

    // A copy of tmp written at proto 33. Later protos must still load its coordinates.
    const auto fixture = "test/save/proto-33-coord-extremes.dat"_s;
    auto w3 = world::deserialize(fixture, loader_policy::ignore);
    for (auto ch : coords)
    {
        fm_assert(w3.at(ch) && !w3.at(ch)->empty(true));
        for (const auto& obj : w3.at(ch)->objects())
            fm_assert(Vector3i(obj->position()).z() == ch.z * tile_size_z);
    }
    fm_assert(w3.has_chunks_at_z(chunk_z_min) && w3.has_chunks_at_z(chunk_z_max));
    w3.chunk_table_prepare_frame();
}

void test_save_chunk_coords_out_of_range()
{
    const auto tmp = "test/test-save-chunk-coords.dat"_s;
    const auto patched = "test/test-save-chunk-coords-patched.dat"_s;
    constexpr auto ch = chunk_coords_{chunk_xy_max, chunk_xy_min, chunk_z_max};
    world w;
    (void)Test::make_test_chunk(w, ch);
    w.serialize(tmp);
    const auto save = Path::read(tmp);
    fm_assert(save);
    constexpr auto z_points = [](i32 z) { return (u16)(z * tile_size_z - most_negative_point_z); };
    const auto header = chunk_header_bytes(ch.x, ch.y, z_points(ch.z));

    // A valid edit must load, so the loads below can only fail on the coordinates.
    constexpr auto ch2 = chunk_coords_{chunk_xy_min, chunk_xy_max, chunk_z_min};
    const auto header2 = chunk_header_bytes(ch2.x, ch2.y, z_points(ch2.z));
    write_patched(patched, *save, {header.data(), header.size()}, {header2.data(), header2.size()});
    {
        auto w2 = world::deserialize(patched, loader_policy::error);
        fm_assert(!w2.at(ch));
        fm_assert(w2.at(ch2) && !w2.at(ch2)->empty(true));
    }

    for (auto xy : { i16(chunk_xy_min - 1), i16(chunk_xy_max + 1) })
    {
        check_chunk_header_rejected(patched, *save, header, chunk_header_bytes(xy, ch.y, z_points(ch.z)));
        check_chunk_header_rejected(patched, *save, header, chunk_header_bytes(ch.x, xy, z_points(ch.z)));
    }
    for (auto z : { z_points(chunk_z_max + 1), u16(z_points(ch.z) - 1), (u16)-1 })
        check_chunk_header_rejected(patched, *save, header, chunk_header_bytes(ch.x, ch.y, z));
}

} // namespace

void Test::test_save()
{
    test_save_1();
}

void Test::test_saves()
{
    test_save_2();
    test_save_objs();
    test_save_nan();
    test_save_light_coefficient();
    test_save_offset_frac();
    test_save_missing_atlas();
    test_save_missing_tile_atlas();
    test_save_missing_door_atlas();
    test_save_door_mid_swing();
    test_save_old_proto();
    test_save_old_missing_tile_atlas();
    test_save_coord_extremes();
    test_save_chunk_coords_out_of_range();
}

} // namespace floormat
