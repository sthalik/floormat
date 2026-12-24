#pragma once
#include "compat/defs.hpp"
#include "compat/enum-bitset-fwd.hpp"
#include "compat/safe-ptr.hpp"
#include "compat/borrowed-ptr-fwd.hpp"
#include "floormat/app.hpp"
#include "keys.hpp"
#include "editor-enums.hpp"
#include "src/global-coords.hpp"
#include "src/object-id.hpp"
#include <cr/Array.h>
#include <cr/Optional.h>

namespace Magnum::ImGuiIntegration { class Context; }

namespace floormat::tests { struct tests_data; }

namespace floormat::imgui { class text_painter_pool; }

namespace floormat::pgo { struct task; struct state; struct scene; }

namespace floormat::mazes { enum class kind : u8; enum class long_route_outside : u8; enum class long_route_entrance : u8; }

namespace floormat {

struct fm_settings;
struct floormat_main;
class world;
class chunk;
class ground_atlas;
class anim_atlas;
struct object;
struct critter;
struct point;
enum mouse_button : unsigned char;
class editor;
template<typename T> struct shared_ptr_wrapper;
struct tests_data_;

struct cursor_state final
{
    Optional<Vector2i> pixel;
    Optional<global_coords> tile;
    Optional<Vector2b> subpixel;
    bool in_imgui = false;

    Optional<struct point> point() const;
};

enum class Cursor: u32 {
    Arrow, TextInput, Wait, Crosshair, WaitArrow,
    ResizeNWSE, ResizeNESW, ResizeWE, ResizeNS, ResizeAll,
    No, Hand, Hidden, HiddenLocked,
};

enum class popup_target_type : unsigned char {
    none, scenery,
};

struct popup_target final {
    object_id id = 0; // todo switch to weak_ptr<object>
    popup_target_type target = popup_target_type::none;
    bool operator==(const popup_target&) const;
};

struct app final : floormat_app
{
    static int run_from_argv(int argc, const char* const* argv);
    static fm_settings parse_cmdline(int argc, const char* const* argv);
    ~app() override;
    object_id get_object_colliding_with_cursor(bool virtual_objects);
    floormat_main& main();
    const struct cursor_state& cursor_state();
    object_id find_clickable_scenery(const Optional<Vector2i>& pixel);
    /// See tile_shader::point_to_pixel(): y ends in .5 when x+y is odd.
    Vector2 point_to_pixel(point pt);
    /// See tile_shader::point_to_pixelʹ(): the pixel whose pick is pt.
    Vector2i point_to_pixelʹ(point pt);
    bptr<critter> ensure_player_character(world& w);
    /// Puts the pixel whose pick is pt at window_size()/2. A half-pixel y lies half a pixel below it.
    void center_camera_on(point pt);

private:
    explicit app(fm_settings&& opts);

    fm_DISABLE_COPY(app);
    fm_DEPRECATED_MOVE(app);

    int exec();

    void update(Ns dt) override;
    void update_world(Ns dt);
    void update_cursor_tile(const Optional<Vector2i>& pixel);
    z_bounds get_z_bounds() override;
    void set_cursor();
    void maybe_initialize_chunk(const chunk_coords_& pos, chunk& c) override;
    void maybe_initialize_chunk_(const chunk_coords_& pos, chunk& c);
    void update_character(Ns dt);
    void reset_world_pre();
    void reset_world_post();
    void reset_world();
    void reset_world(class world&& w);

    void draw() override;

    [[nodiscard]] bool do_imgui_key(const sdl2::EvKey& ev, bool is_down);
    [[nodiscard]] bool do_imgui_click(const sdl2::EvClick& ev, bool is_down);
    [[nodiscard]] bool do_tests_key(const key_event& ev, bool is_down);

    void on_mouse_move(const mouse_move_event& event, const sdl2::EvMove& ev) noexcept override;
    void on_mouse_up_down(const mouse_button_event& event, bool is_down, const sdl2::EvClick& ev) noexcept override;
    void on_mouse_scroll(const mouse_scroll_event& event, const sdl2::EvScroll& ev) noexcept override;
    void on_key_up_down(const key_event& event, bool is_down, const sdl2::EvKey& ev) noexcept override;
    Pair<key, int> resolve_keybinding(int k, int mods);
    Pair<int, int> keycode_for_key(key k);
    void on_text_input_event(const text_input_event& event) noexcept override;
    //bool on_text_editing_event(const text_editing_event& event) noexcept override;
    void on_viewport_event(const Magnum::Math::Vector2<int>& size) noexcept override;
    void on_any_event(const any_event& event) noexcept override;
    void on_focus_in() noexcept override;
    void on_focus_out() noexcept override;
    void on_mouse_leave() noexcept override;
    void on_mouse_enter() noexcept override;

    void do_mouse_move(int modifiers);
    void do_mouse_up_down(u8 button, bool is_down, int modifiers);
    void do_mouse_scroll(int offset);

    void do_quicksave();
    void do_quickload();
    void do_load_file();
    void load_world_file(StringView path);
    static String resolve_load_game_path(StringView name, StringView user_data_dir);
    void do_new_file();
    void do_escape();

    void draw_collision_boxes();
    void draw_clickables();
    void draw_light_info();
    void draw_text_painter_test();
    void draw_lightmap_test(float main_menu_height);
    void draw_load_pane(float main_menu_height);
    void do_lightmap_test();

    void draw_editor_pane(float main_menu_height);
    void draw_inspector();
    static void entity_inspector_name(char(&buf)[10], object_id id);
    static void entity_friendly_name(char* buf, usize len, const object& obj);
    static void inspector_window_title(char(&buf)[140], const object& obj);
    bool check_inspector_exists(const popup_target& p);
    void set_cursor_from_imgui();
    void draw_cursor();
    void init_imgui(Vector2i size);
    void configure_imgui(float scale);
    void draw_ui();
    float draw_main_menu();
    void draw_fps();
    void draw_tile_under_cursor();
    void draw_z_level();
    void do_popup_menu();
    void kill_popups(bool hard);

    using key_set = enum_bitset<key, key_COUNT>;
    void do_key(key k, int mods, int keycode);
    void do_key(key k);
    void do_set_mode(editor_mode mode);
    void do_rotate(bool backward);
    void do_emit_timestamp();
    void apply_commands(const key_set& k);
    int get_key_modifiers();
    void clear_keys(key min_inclusive, key max_exclusive);
    void clear_keys();
    void clear_non_global_keys();
    void clear_non_repeated_keys();

    void do_camera(const Ns& dt, const key_set& cmds, int mods);
    void reset_camera_offset();
    /// Moves the cursor to the pixel whose pick is pt.
    void set_cursor_at(point pt);

    void set_key_state(key k, bool is_pressed);
    void set_modifier_state(int kmod, bool is_pressed);
    void set_mouse_button_state(u8 button, bool is_pressed);
    void move_cursor_to(point pt);
    void scroll(i8 offset);
    void release_all_input();
    point cursor_point();
    void set_window_size(Vector2i size);

    void driver_start();
    void driver_tick();
    void driver_draw_overlay();
    void driver_save_world(u32 scene_number, StringView scene_name, bool is_post);

    void populate_hole_stress_test();
    void populate_labyrinth();
    void populate_raycast_fractal();
    void populate_sweep_aabb_slit();
    void populate_l_corridor();
    void populate_scene_benchmark();
    void populate_scene_benchmark_walkable(u8 width);
    void populate_scene_diagonal(u8 half_width);
    void populate_scene_slide(bool dense);
    void populate_scene_maze1();
    void populate_scene_maze2();
    void populate_scene_maze3(mazes::kind k);
    void populate_scene_grids(u32 num_pins = 0);
    void add_grid_pin(u32 n);
    void populate_scene_raycast_pins();
    void populate_scene_lightmap();
    void populate_scene_cover();
    static point maze_corner(u32 k);
    static point lightmap_light(u32 k);
    static point maze2_start();
    static point maze2_goal();
    void populate_scene_benchmark_all_z();
    void populate_scene_clickables();

    pgo::task click_at_cursor(u8 button);
    pgo::task click_at(point pt, u8 button);
    pgo::task press_and_hold(point pt, u8 button, u32 num_frames);

    pgo::task inject_key_press(key k, u32 held_frames);
    pgo::task inject_click(Vector2i pos, mouse_button button);
    pgo::task drag_along(point from, Vector2i step, u32 count, u8 button);
    pgo::task pan_along_path(ArrayView<const point> path);
    pgo::task hold_for(Ns dt);
    pgo::task scene_modes();
    pgo::task scene_input_events();
    pgo::task scene_popup_target();
    pgo::task scene_door();
    pgo::task scene_vobj_click();
    pgo::task scene_ground_editor();
    pgo::task scene_drag_paint();
    pgo::task scene_benchmark();
    pgo::task scene_walk();
    pgo::task scene_slide();
    pgo::task scene_npcs();
    pgo::task scene_maze1();
    pgo::task scene_raycast();
    pgo::task scene_object_ids();
    pgo::task scene_maze2();
    pgo::task scene_maze3();
    pgo::task scene_maze_exit();
    pgo::task scene_maze4();
    pgo::task scene_maze5();
    pgo::task scene_maze6();
    pgo::task scene_long_route(mazes::long_route_outside outside, mazes::long_route_entrance entrance);
    pgo::task scene_maze_test();
    pgo::task scene_grids();
    pgo::task scene_lightmap();
    pgo::task scene_window_sized_lightmap();
    pgo::task scene_cover();
    pgo::task scene_cover_ai();
    pgo::task scene_cover_ai_map();
    pgo::task scene_cover_wait();
    pgo::task scene_cover_chase();
    pgo::task scene_cover_chase_teleport();
    pgo::task scene_cover_chase_impl(bool is_teleport);
    pgo::task scene_clickables();
    pgo::task scene_torture_flat();
    pgo::task scene_torture_all_z();
    pgo::task scene_overlays();

    [[nodiscard]] bool tests_handle_key(const key_event& e, bool is_down);
    [[nodiscard]] bool tests_handle_mouse_click(const mouse_button_event& e, bool is_down);
    [[nodiscard]] bool tests_handle_mouse_move(const mouse_move_event& e);
    void tests_pre_update(Ns dt);
    void tests_post_update(Ns dt);
    void draw_tests_pane(float width);
    void draw_tests_overlay();
    void tests_reset_mode();
    void tests_leave_mode();
    tests::tests_data& tests();

    void reserve_inspector_array();
    void add_inspector(popup_target p);
    void erase_inspector(usize index, isize count = 1);
    void kill_inspectors();

    static ArrayView<const struct pgo::scene> scenes() noexcept;
    static bool pgo_driver_use_short_scenes();

    Array<chunk_coords_> _chunk_bounds_array;
    u64 _timestamp = 0;
    floormat_main* M;
    safe_ptr<ImGuiIntegration::Context> _imgui;
    safe_ptr<tests_data_> _tests;
    safe_ptr<editor> _editor;
    safe_ptr<key_set> keys_;
    safe_ptr<imgui::text_painter_pool> _text_pool;
    safe_ptr<pgo::state> _driver;
    struct key_modifiers_ { int data[key_COUNT]; } key_modifiers;
    Array<popup_target> inspectors;
    object_id _character_id = 0;
    struct cursor_state cursor;
    popup_target _popup_target;

    Optional<chunk_coords_> tested_light_chunk;

    i8 _z_level = 0;

    bool _pending_popup       : 1 = false;
    bool _render_bboxes       : 1 = false;
    bool _render_clickables   : 1 = false;
    bool _render_vobjs        : 1 = true;
    bool _render_lightmap     : 1 = false;
    bool _render_all_z_levels : 1 = true;
    bool _test_text_painter   : 1 = false;
    bool _show_load_pane      : 1 = false;
    bool _update_all_chunks   : 1 = false;
};

} // namespace floormat
