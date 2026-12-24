#include "app.hpp"
#include "compat/borrowed-ptr.inl"
#include "src/object-components.hpp"
#include "src/object-ref.hpp"
#include "src/component-table.inl"
#include "src/critter-script.hpp"
#include "src/world.hpp"
#include "src/anim-atlas.hpp"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/light.hpp"
#include "loader/loader.hpp"
#include <bit>
#include <cr/Pointer.h>
#include <cr/StringView.h>

namespace floormat::Test {

namespace {

template<typename Component, auto Enumerator, typename Member>
constexpr inline bool is_field_type_of_member =
    std::is_same_v<field_type<Enumerator, Component>, std::remove_const_t<Member>>;

static_assert(is_field_type_of_member<Position, position_field::coord, decltype(object::coord)>);
static_assert(is_field_type_of_member<Position, position_field::offset, decltype(object::offset)>);
static_assert(is_field_type_of_member<Position, position_field::z_offset, decltype(object::z_offset)>);
static_assert(is_field_type_of_member<Collider, collider_field::bbox_offset, decltype(object::bbox_offset)>);
static_assert(is_field_type_of_member<Collider, collider_field::bbox_size, decltype(object::bbox_size)>);
static_assert(is_field_type_of_member<Collider, collider_field::pass, decltype(object::pass)>);
static_assert(is_field_type_of_member<Renderable, renderable_field::atlas, decltype(object::atlas)>);
static_assert(is_field_type_of_member<Renderable, renderable_field::r, decltype(object::r)>);
static_assert(is_field_type_of_member<Renderable, renderable_field::frame, decltype(object::frame)>);
static_assert(is_field_type_of_member<Renderable, renderable_field::delta, decltype(object::delta)>);
static_assert(is_field_type_of_member<Persistence, persistence_field::ephemeral, decltype(object::ephemeral)>);

static_assert(is_field_type_of_member<Interactible, interactible_field::active, decltype(generic_scenery::active)>);
static_assert(is_field_type_of_member<Interactible, interactible_field::active, decltype(door_scenery::active)>);
static_assert(is_field_type_of_member<Interactible, interactible_field::interactive,
                                      decltype(generic_scenery::interactive)>);
static_assert(is_field_type_of_member<Interactible, interactible_field::interactive,
                                      decltype(door_scenery::interactive)>);
static_assert(is_field_type_of_member<Door, door_field::closing, decltype(door_scenery::closing)>);

static_assert(is_field_type_of_member<Critter, critter_field::speed, decltype(critter::speed)>);
static_assert(is_field_type_of_member<Critter, critter_field::moves, decltype(critter::moves)>);
static_assert(is_field_type_of_member<Critter, critter_field::last_walk, decltype(critter::last_walk)>);
static_assert(is_field_type_of_member<Critter, critter_field::playable, decltype(critter::playable)>);
static_assert(is_field_type_of_member<Critter, critter_field::anim_speed, decltype(critter::anim_speed)>);
static_assert(is_field_type_of_member<Critter, critter_field::anim_progress, decltype(critter::anim_progress)>);
static_assert(is_field_type_of_member<Critter, critter_field::last_frame_no, decltype(critter::last_frame_no)>);
static_assert(is_field_type_of_member<Named, named_field::name, decltype(critter::name)>);
static_assert(is_field_type_of_member<Scripted, scripted_field::script, decltype(critter::script)>);

static_assert(is_field_type_of_member<Light, light_field::max_distance, decltype(light::max_distance)>);
static_assert(is_field_type_of_member<Light, light_field::radius, decltype(light::radius)>);
static_assert(is_field_type_of_member<Light, light_field::color, decltype(light::color)>);
static_assert(is_field_type_of_member<Light, light_field::falloff, decltype(light::falloff)>);
static_assert(is_field_type_of_member<Light, light_field::enabled, decltype(light::enabled)>);
static_assert(is_field_type_of_member<Hole, hole_field::height, decltype(hole::height)>);
static_assert(is_field_type_of_member<Hole, hole_field::flags, decltype(hole::flags)>);

static_assert(is_bitwise_movable<field_type<renderable_field::atlas, Renderable>>);
static_assert(is_bitwise_movable<field_type<named_field::name, Named>>);
static_assert(is_bitwise_movable<field_type<scripted_field::script, Scripted>>);

template<typename Archetype, typename... Components>
constexpr inline bool has_components = is_subset_of<type_list<Components...>, Archetype>;

static_assert(has_components<generic_scenery_archetype, Scenery, Interactible>);
static_assert(has_components<door_scenery_archetype, Scenery, Interactible, Door>);
static_assert(!has_components<generic_scenery_archetype, Door>);
static_assert(!has_components<critter_archetype, Scenery>);
static_assert(!has_components<light_archetype, Scenery>);
static_assert(!has_components<hole_archetype, Scenery>);

template<typename Archetype> struct archetype_traits;

template<typename... Components> struct archetype_traits<type_list<Components...>>
{
    static_assert((is_name_portable<Components> && ...));
    static_assert(has_components<type_list<Components...>, Position, Collider, Renderable, Persistence>);

    using table = component_table<Components...>;
};

template<typename Archetype> using table_of = archetype_traits<Archetype>::table;

template<typename F>
void visit_object_fields(const object& e, const F& f)
{
    f.template operator()<position_field::coord>(e.coord);
    f.template operator()<position_field::offset>(e.offset);
    f.template operator()<position_field::z_offset>(e.z_offset);
    f.template operator()<collider_field::bbox_offset>(e.bbox_offset);
    f.template operator()<collider_field::bbox_size>(e.bbox_size);
    f.template operator()<collider_field::pass>(e.pass);
    f.template operator()<renderable_field::atlas>(e.atlas);
    f.template operator()<renderable_field::r>(e.r);
    f.template operator()<renderable_field::frame>(e.frame);
    f.template operator()<renderable_field::delta>(e.delta);
    f.template operator()<persistence_field::ephemeral>(e.ephemeral);
}

template<typename F>
void visit_fields(const generic_scenery& e, const F& f)
{
    visit_object_fields(e, f);
    f.template operator()<interactible_field::active>(e.active);
    f.template operator()<interactible_field::interactive>(e.interactive);
}

template<typename F>
void visit_fields(const door_scenery& e, const F& f)
{
    visit_object_fields(e, f);
    f.template operator()<interactible_field::active>(e.active);
    f.template operator()<interactible_field::interactive>(e.interactive);
    f.template operator()<door_field::closing>(e.closing);
}

template<typename F>
void visit_fields(const critter& e, const F& f)
{
    visit_object_fields(e, f);
    f.template operator()<critter_field::speed>(e.speed);
    f.template operator()<critter_field::moves>(e.moves);
    f.template operator()<critter_field::last_walk>(e.last_walk);
    f.template operator()<critter_field::playable>(e.playable);
    f.template operator()<critter_field::anim_speed>(e.anim_speed);
    f.template operator()<critter_field::anim_progress>(e.anim_progress);
    f.template operator()<critter_field::last_frame_no>(e.last_frame_no);
    f.template operator()<named_field::name>(e.name);
}

template<typename F>
void visit_fields(const light& e, const F& f)
{
    visit_object_fields(e, f);
    f.template operator()<light_field::max_distance>(e.max_distance);
    f.template operator()<light_field::radius>(e.radius);
    f.template operator()<light_field::color>(e.color);
    f.template operator()<light_field::falloff>(e.falloff);
    f.template operator()<light_field::enabled>(e.enabled);
}

template<typename F>
void visit_fields(const hole& e, const F& f)
{
    visit_object_fields(e, f);
    f.template operator()<hole_field::height>(e.height);
    f.template operator()<hole_field::flags>(e.flags);
}

template<typename Table, typename T>
void insert_copy(Table& table, const T& e)
{
    const auto row = table.insert_row(e.id);
    visit_fields(e, [&]<auto Enumerator>(const auto& member) { table[row].template set<Enumerator>(member); });
}

template<typename Table, typename T>
void check_copy(const Table& table, u32 row, const T& e)
{
    fm_assert(table[row].id() == e.id);
    visit_fields(e, [&]<auto Enumerator, typename Field>(const Field& member) {
        const Field& field = table[row].template get<Enumerator>();
        if constexpr (std::is_same_v<Field, critter::move_s>)
            fm_assert(std::bit_cast<u8>(field) == std::bit_cast<u8>(member));
        else
            fm_assert(field == member);
    });
}

template<typename Archetype, typename T>
void test_copies_of_objects(const T& a, const T& b)
{
    table_of<Archetype> table, table2;
    insert_copy(table, a);
    insert_copy(table, b);
    fm_assert(table.size() == 2);
    check_copy(table, 0, a);
    check_copy(table, 1, b);

    fm_assert(table.move_row_to(table2, 0) == 0);
    fm_assert(table.size() == 1 && table2.size() == 1);
    check_copy(table2, 0, a);
    check_copy(table, 0, b);
}

void set_object_fields(object& e)
{
    e.frame = 1;
    e.delta = 123'456'789;
    e.ephemeral = true;
}

void test_archetypes()
{
    constexpr chunk_coords_ ch{-3, 5, 1};
    auto w = world();

    {
        auto proto = scenery_proto(loader.scenery("table1"));
        const auto aʹ = w.make_scenery(w.make_id(), {ch, {1, 2}}, scenery_proto(proto));
        proto.offset = {-7, 9};
        proto.z_offset = 11;
        proto.bbox_offset = {3, -5};
        proto.bbox_size = {17, 19};
        proto.pass = pass_mode::shoot_through;
        const auto bʹ = w.make_scenery(w.make_id(), {ch, {4, 2}}, move(proto));
        auto& b = static_cast<generic_scenery&>(*bʹ);
        set_object_fields(b);
        b.active = true;
        b.interactive = true;
        test_copies_of_objects<generic_scenery_archetype>(static_cast<const generic_scenery&>(*aʹ), b);
    }
    {
        const auto aʹ = w.make_scenery(w.make_id(), {ch, {1, 5}}, scenery_proto(loader.scenery("door1")));
        const auto bʹ = w.make_scenery(w.make_id(), {ch, {4, 5}}, scenery_proto(loader.scenery("door1")));
        auto& a = static_cast<door_scenery&>(*aʹ);
        auto& b = static_cast<door_scenery&>(*bʹ);
        set_object_fields(b);
        a.closing = true;
        a.active = false;
        b.closing = false;
        b.active = true;
        test_copies_of_objects<door_scenery_archetype>(a, b);
    }
    {
        auto proto = critter_proto{};
        proto.name = "a name too long for the string's internal buffer"_s;
        proto.r = rotation::SW;
        proto.speed = 2.5f;
        proto.anim_speed = 0.75f;
        proto.playable = true;
        const auto aʹ = w.make_object<critter>(w.make_id(), {ch, {8, 2}}, critter_proto{});
        const auto bʹ = w.make_object<critter>(w.make_id(), {ch, {10, 2}}, move(proto));
        auto& b = *bʹ;
        set_object_fields(b);
        b.moves.R = b.moves.AUTO = true;
        b.last_walk = critter::walk_result::displaced;
        b.anim_progress = 34'567;
        b.last_frame_no = u64{1} << 40;
        test_copies_of_objects<critter_archetype>(*aʹ, b);
    }
    {
        auto proto = light_proto{};
        proto.max_distance = 6;
        proto.radius = 0.5f;
        proto.color = {1, 2, 3, 4};
        proto.falloff = light_falloff::quadratic;
        proto.enabled = false;
        const auto aʹ = w.make_object<light>(w.make_id(), {ch, {8, 8}}, light_proto{});
        const auto bʹ = w.make_object<light>(w.make_id(), {ch, {10, 8}}, light_proto(proto));
        set_object_fields(*bʹ);
        test_copies_of_objects<light_archetype>(*aʹ, *bʹ);
    }
    {
        auto proto = hole_proto{};
        proto.height = 23;
        proto.flags.enabled = false;
        const auto aʹ = w.make_object<hole>(w.make_id(), {ch, {1, 10}}, hole_proto{});
        const auto bʹ = w.make_object<hole>(w.make_id(), {ch, {5, 10}}, hole_proto(proto));
        set_object_fields(*bʹ);
        test_copies_of_objects<hole_archetype>(*aʹ, *bʹ);
    }
}

void test_door_ref()
{
    static_assert(sizeof(door_ref) == sizeof(void*));
    static_assert(std::is_same_v<decltype(std::declval<door_ref>().frame()), u16&>);
    static_assert(std::is_same_v<decltype(std::declval<const_door_ref>().frame()), const u16&>);

    auto w = world();
    const auto doorʹ = w.make_scenery(w.make_id(), {{}, {4, 4}}, scenery_proto(loader.scenery("door1")));
    auto& e = static_cast<door_scenery&>(*doorʹ);
    const door_ref door{e};
    const const_door_ref const_door{e};

    fm_assert(&door.coord() == &e.coord && &door.offset() == &e.offset && &door.z_offset() == &e.z_offset);
    fm_assert(&door.bbox_offset() == &e.bbox_offset && &door.bbox_size() == &e.bbox_size && &door.pass() == &e.pass);
    fm_assert(&door.atlas() == &e.atlas && &door.r() == &e.r);
    fm_assert(&door.frame() == &e.frame && &door.delta() == &e.delta);

    for (auto flags = 0u; flags < 1u << 4; flags++)
    {
        const bool is_ephemeral = flags & 1, is_active = flags & 2, is_interactive = flags & 4, is_closing = flags & 8;
        door.set_ephemeral(is_ephemeral);
        door.set_active(is_active);
        door.set_interactive(is_interactive);
        door.set_closing(is_closing);
        fm_assert(e.ephemeral == is_ephemeral && e.active == is_active);
        fm_assert(e.interactive == is_interactive && e.closing == is_closing);
        fm_assert(const_door.is_ephemeral() == is_ephemeral && const_door.is_active() == is_active);
        fm_assert(const_door.is_interactive() == is_interactive && const_door.is_closing() == is_closing);
    }
}

struct call_counts
{
    u32 num_inits = 0, num_destroys = 0, num_deletes = 0;

    bool operator==(const call_counts&) const = default;
};

struct counting_script final : critter_script
{
    call_counts& counts;

    explicit counting_script(call_counts& counts) : counts{counts} {}

    StringView name() const override { return "counting"_s; }
    const void* id() const override { return &script_id; }
    void on_init(const bptr<critter>&) override { counts.num_inits++; }
    void on_update(const bptr<critter>&, usize&, const Ns&) override {}
    void on_destroy(const bptr<critter>&, script_destroy_reason) override { counts.num_destroys++; }
    void delete_self() override { counts.num_deletes++; delete this; }

private:
    static constexpr char script_id = 0;
};

void test_moved_scripts()
{
    using script_type = Script<critter_script, critter>;
    static_assert(!std::is_copy_constructible_v<script_type> && !std::is_copy_assignable_v<script_type>);

    auto w = world();
    const auto Cʹ = w.make_object<critter>(w.make_id(), {{}, {2, 2}}, critter_proto{});
    auto counts = call_counts{};
    auto* const p = new counting_script{counts};
    script_type script;
    script.do_initialize(Cʹ);
    script.do_reassign(p, Cʹ);
    fm_assert(counts == call_counts{.num_inits = 1});

    const auto check_moved = [&](script_type& to, const script_type& from) {
        fm_assert(to.state() == script_lifecycle::created && to && to.operator->() == p);
        fm_assert(from.state() == script_lifecycle::torn_down && !from);
        fm_assert(counts == call_counts{.num_inits = 1});
    };

    auto script2 = script_type{move(script)};
    check_moved(script2, script);
    script = move(script2);
    check_moved(script, script2);

    constexpr auto field = scripted_field::script;
    table_of<critter_archetype> table, table2;
    table.insert_row(object_id{20});
    fm_assert(table.get<field>(0).state() == script_lifecycle::no_init);
    table.set<field>(0, move(script));
    check_moved(table.get<field>(0), script);

    for (u32 i = 1; i < 40; i++)
        fm_assert(table.insert_row(object_id{20 + i}) == i);
    check_moved(table.get<field>(0), script);

    table2.insert_row(object_id{10});
    fm_assert(table.move_row_to(table2, 0) == 1);
    fm_assert(table.size() == 39 && table2.size() == 2);
    for (u32 i = 0; i < table.size(); i++)
        fm_assert(table.get<field>(i).state() == script_lifecycle::no_init);
    fm_assert(table2.get<field>(0).state() == script_lifecycle::no_init);
    check_moved(table2.get<field>(1), script);

    table2.erase_row(0);
    fm_assert(table2.size() == 1 && table2[0].id() == object_id{20});
    auto& stored = table2.get<field>(0);
    check_moved(stored, script);
    stored.do_destroy_pre(Cʹ, script_destroy_reason::kill);
    stored.do_finish_destroy();
    fm_assert(stored.state() == script_lifecycle::torn_down && !stored);
    fm_assert(counts == call_counts{.num_inits = 1, .num_destroys = 1, .num_deletes = 1});
    table2.erase_row(0);
    fm_assert(table2.empty());
}

} // namespace

void test_object_components()
{
    test_archetypes();
    test_door_ref();
    test_moved_scripts();
}

} // namespace floormat::Test
