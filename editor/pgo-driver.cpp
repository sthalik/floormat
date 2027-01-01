#include "pgo-driver.hpp"
#include "pgo-scenes.hpp"
#include "app.hpp"
#include "editor.hpp"
#include "ground-editor.hpp"
#include "wall-editor.hpp"
#include "vobj-editor.hpp"
#include "keys.hpp"
#include "tests-private.hpp"
#include "mazes.hpp"
#include "raycast-draw.hpp"
#include "imgui-color.hpp"
#include "random/random.hpp"
#include "loader/loader.hpp"
#include "loader/ground-cell.hpp"
#include "loader/wall-cell.hpp"
#include "src/ground-atlas.hpp"
#include "src/wall-atlas.hpp"
#include "src/point.inl"
#include "src/tile-defs.hpp"
#include "src/grid-pass.hpp"
#include "src/grid-registry.hpp"
#include "src/grid-cover.hpp"
#include "src/tile.hpp"
#include "src/world.hpp"
#include "src/object-storage.inl"
#include "src/critter.hpp"
#include "src/anim-atlas.hpp"
#include "src/scenery.hpp"
#include "src/scenery-proto.hpp"
#include "src/light.hpp"
#include "src/hole.hpp"
#include "src/critter-script.hpp"
#include "src/search-astar.hpp"
#include "src/search-pred.hpp"
#include "src/search-result.hpp"
#include "src/search-cache.hpp"
#include "src/raycast.hpp"
#include "src/collision.hpp"
#include "src/pass-through.hpp"
#include "src/spatial-index.hpp"
#include "main/clickable.hpp"
#include "shaders/shader.hpp"
#include "shaders/lightmap.hpp"
#include <mg/Image.h>
#include <mg/PixelFormat.h>
#include <mg/Renderer.h>
#include <mg/BatchFunctions.h>
#include <mg/Functions.h>
#include <mg/ImGuiIntegration/Integration.h>
#include <mg/Sdl2Application.h>
#include "compat/array-size.hpp"
#include "compat/assert.hpp"
#include "compat/debug.hpp"
#include "compat/enum-bitset.hpp"
#include "compat/enumerate.hpp"
#include "compat/function-view.hpp"
#include "compat/hash.hpp"
#include "compat/pairwise.hpp"
#include "compat/borrowed-ptr.hpp"
#include "compat/nanosecond.inl"
#include "compat/nanosecond.hpp"
#include "compat/timer.hpp"
#include "compat/valgrind.hpp"
#include "floormat/events.hpp"
#include "floormat/main.hpp"
#include "floormat/settings.hpp"
#include <bit>
#include <cstdio>
#include <numeric>
#include <imgui_internal.h>
#include <SDL_video.h>
#include <cr/GrowableArray.h>
#include <cr/StructuredBindings.h>

#ifdef FLOORMAT_NO_PGO_DRIVER

// pgo::state still exists -- events.cpp reads `running` and `mods` off it -- so only the
// out-of-line task dtor its member needs is defined. No coroutine is ever created here.
namespace floormat::pgo { task::~task() noexcept = default; }

namespace floormat {

// scenes() is declared but not defined: parse_cmdline() only calls it to validate
// --scenes, which this build doesn't accept.
void app::driver_start() {}
void app::driver_tick() {}
void app::driver_draw_overlay() {}

} // namespace floormat

#else

namespace floormat {

ArrayView<const pgo::scene> app::scenes() noexcept
{
#define FM_SCENE(name, mode_) { #name, &app::name, driver_mode::mode_, }
    static constexpr pgo::scene Scenes[] = {
        FM_SCENE(scene_modes, coverage),
        FM_SCENE(scene_input_events, coverage),
        FM_SCENE(scene_popup_target, coverage),
        FM_SCENE(scene_door, coverage),
        FM_SCENE(scene_vobj_click, coverage),
        FM_SCENE(scene_ground_editor, coverage),
        FM_SCENE(scene_drag_paint, coverage),
        FM_SCENE(scene_maze_test, coverage),
        FM_SCENE(scene_benchmark, profile),
        FM_SCENE(scene_walk, profile),
        FM_SCENE(scene_slide, profile),
        FM_SCENE(scene_npcs, profile),
        FM_SCENE(scene_maze1, profile),
        FM_SCENE(scene_maze2, profile),
        FM_SCENE(scene_maze3, profile),
        FM_SCENE(scene_maze_exit, profile),
        FM_SCENE(scene_maze4, profile),
        FM_SCENE(scene_maze5, profile),
        FM_SCENE(scene_maze6, profile),
        FM_SCENE(scene_raycast, profile),
        FM_SCENE(scene_object_ids, profile),
        FM_SCENE(scene_grids, profile),
        FM_SCENE(scene_lightmap, profile),
        FM_SCENE(scene_window_sized_lightmap, profile),
        FM_SCENE(scene_cover, profile),
        FM_SCENE(scene_cover_ai, coverage),
        FM_SCENE(scene_cover_ai_map, coverage),
        FM_SCENE(scene_cover_wait, coverage),
        FM_SCENE(scene_cover_chase, coverage),
        FM_SCENE(scene_cover_chase_teleport, coverage),
        FM_SCENE(scene_clickables, profile),
        FM_SCENE(scene_torture_flat, profile),
        FM_SCENE(scene_torture_all_z, profile),
        FM_SCENE(scene_overlays, profile),
    };
#undef FM_SCENE

    static_assert(array_size(Scenes) <= 64); // pgo::state::scene_mask

    return Scenes;
}

bool app::pgo_driver_use_short_scenes()
{
    static const bool ret = [] {
        const auto* s = getenv("FLOORMAT_PGO_DRIVER_SHORTEN_SCENES");
        return s && *s && !(s[0] == '0' && !s[1]);
    }();
    return ret;
}

} // namespace floormat

namespace floormat::pgo {

task task::promise_type::get_return_object() { return task{handle_type::from_promise(*this)}; }
std::suspend_always task::promise_type::initial_suspend() noexcept { return {}; }
std::suspend_always task::promise_type::final_suspend() noexcept { return {}; }
void task::promise_type::return_void() noexcept {}
void task::promise_type::unhandled_exception() { fm_abort("%s", "exception escaped a driver scene"); }

std::suspend_always task::promise_type::yield_value(pause p) noexcept
{
    fm_assert(p.num_frames > 0);
    current = p;
    // Suspending already costs the rest of this tick, so the stored count is one less
    // than asked. `co_yield {1}` means "resume on the next tick", not "skip a tick".
    frames_to_wait = p.num_frames - 1;
    return {};
}

bool task::promise_type::sub_awaiter::await_ready() const noexcept { return p.sub.done(); }
void task::promise_type::sub_awaiter::await_suspend(handle_type) noexcept {}
void task::promise_type::sub_awaiter::await_resume() const noexcept { p.sub = {}; }

task::task(handle_type h) noexcept: h{h} {}
task::~task() noexcept { if (h) h.destroy(); }
task::task(task&& other) noexcept: h{other.h} { other.h = {}; }
bool task::done() const noexcept { return !h || h.done(); }

task& task::operator=(task&& other) noexcept
{
    if (this != &other)
    {
        if (h)
            h.destroy();
        h = other.h;
        other.h = {};
    }
    return *this;
}

void task::start()
{
    // initial_suspend is suspend_always, so the body hasn't started yet.
    fm_assert(!done());
    h.resume();
}

void task::tick()
{
    fm_assert(!done());
    auto& p = h.promise();
    if (!p.sub.done())
    {
        p.sub.tick();
        if (!p.sub.done())
            return;
        // Falls through on the tick the sub finishes, so this task resumes in that same tick.
        // That is what the loop form's last ++it did.
    }
    if (p.frames_to_wait != 0)
    {
        p.frames_to_wait--;
        return;
    }
    h.resume();
}

task::iterator task::begin() { start(); return iterator{h}; }
task::sentinel task::end() noexcept { return {}; }

task::promise_type::sub_awaiter task::promise_type::await_transform(task&& t)
{
    fm_assert(sub.done());
    sub = move(t);
    sub.start();
    return sub_awaiter{*this};
}

task::iterator& task::iterator::operator++()
{
    // Resuming h directly would skip an active sub-task, so the two forms don't mix.
    fm_assert(h.promise().sub.done());
    h.resume();
    return *this;
}

const pause& task::iterator::operator*() const noexcept { return h.promise().current; }
bool task::iterator::operator==(sentinel) const noexcept { return !h || h.done(); }

} // namespace floormat::pgo

namespace floormat {

using pgo::task;

namespace {

// How fast the camera walks a found route, in pixels of world per frame. A critter covers about
// 9 px a frame, so this is a brisk walk -- roughly a chunk and a half of screen a second at 60 Hz.
// The fixed frame count this replaces divided the whole route by 60 instead, which on the longest
// maze leg came to a chunk of world per frame.
constexpr float pan_speed = tile_size_xy/4.f;
// Walking all of a maze route at that rate would take minutes -- one leg is 65605 px. So it is
// cut into segments and each gets a frame budget, which puts the camera in four places along the
// route instead of crawling the first chunk of it. The overlay draws the whole route regardless.
constexpr u32 pan_segments = 4, pan_segment_frames = 64;
constexpr float pan_segment_px = (float)pan_segment_frames * pan_speed;
// The same segment length, so a short pan stops the camera at the same four places.
constexpr u32 short_pan_segment_frames = 4;
constexpr float short_pan_speed = pan_segment_px / (float)short_pan_segment_frames;

constexpr auto short_hold_dt = Second/10;
constexpr u32 short_dwell_frames = 1;

// Which waypoints of scene_raycast's circle one frame's batch of rays takes. `radar` takes the
// batch adjacent and advances the whole wedge by its own size, so the beam turns by exactly its own
// width a frame -- 1.2 to 5.9 degrees depending on radius, a revolution in one to five seconds --
// and covers the circle with no gap and no overlap. `spokes` instead cuts the circle into one
// sector per ray and takes the same offset inside each, which spreads the batch out but stops
// reading as motion; there the per-frame advance is a stride that has to be coprime with the frame
// count. Either casts every waypoint exactly once per radius.
enum class ray_order : u8 { spokes, radar };
constexpr inline auto scene_raycast_ray_order = ray_order::radar;

// Which offset inside a sector frame f takes, under `spokes`. Taking them in order advances every
// spoke by one waypoint a frame -- a fiftieth of a degree at the longest radius -- so consecutive
// frames draw the same picture. An eighth of a sector is 1.4 degrees a frame, a revolution in
// about four seconds, and still far enough that no frame repeats its neighbour's rays. Any stride
// coprime with the frame count visits every offset exactly once; the golden ratio does that too
// but turns the spokes faster than the eye follows.
constexpr inline u32 frame_stride_divisor = 8;

u32 frame_stride(u32 num_frames)
{
    auto s = num_frames / frame_stride_divisor;
    while (s > 1 && std::gcd(s, num_frames) != 1)
        s--;
    return Math::max(s, 1u);
}

Vector2i sprite_center_pixel(app& A, const object& e)
{
    auto& M = A.main();
    const auto cl = clickable_for_object(e, M.drawn_window_size(), M.drawn_camera_offset());
    if (!cl)
        fm_abort("no clickable for object %zu", (usize)e.id);
    const auto pixel = cl->dest.center();
    fm_assert(A.find_clickable_scenery(pixel) == e.id);
    return pixel;
}

// The k-th cell of a chunk walked in one of five orders. Each order visits every cell once, so an
// atlas with up to TILE_COUNT variants never paints over itself.
local_coords ground_pattern_cell(u32 pattern, u32 k)
{
    constexpr int n = TILE_MAX_DIM;
    fm_assert(k < TILE_COUNT);
    switch (pattern % 5)
    {
    case 0: // rows, alternating direction
    {
        const int y = int(k) / n, x = int(k) % n;
        return { y & 1 ? n-1 - x : x, y };
    }
    case 1: // diagonals
        for (int d = 0; ; d++)
            for (int x = Math::max(0, d - (n-1)); x <= Math::min(d, n-1); x++)
                if (k-- == 0)
                    return { x, d - x };
    case 2: // checkerboard, one colour then the other
    {
        const int half = int(TILE_COUNT/2), j = int(k) % half, y = j / (n/2);
        return { 2*(j % (n/2)) + ((y + int(k) / half) & 1), y };
    }
    case 3: // rings, outermost first, each clockwise
        for (int lo = 0; ; lo++)
            for (int e = 0, hi = n-1 - lo; e < 4; e++)
                for (int s = 0; s < hi - lo; s++)
                    if (k-- == 0)
                    {
                        const int xs[] = { lo+s, hi, hi-s, lo }, ys[] = { lo, lo+s, hi, hi-s };
                        return { xs[e], ys[e] };
                    }
    default: // square spiral out from the middle
    {
        constexpr int dx[] = { 1, 0, -1, 0 }, dy[] = { 0, 1, 0, -1 };
        int x = n/2 - 1, y = n/2 - 1;
        for (u32 leg = 0; ; leg++)
            for (u32 s = 0; s <= leg/2; s++)
            {
                if (x >= 0 && y >= 0 && x < n && y < n && k-- == 0)
                    return { x, y };
                x += dx[leg % 4];
                y += dy[leg % 4];
            }
    }
    }
}

constexpr auto raycast_params = Pass::Params{16, pass_mode::shoot_through};

} // namespace

void app::set_key_state(key k, bool is_pressed)
{
    // One-shot keys are wiped by clear_non_repeated_keys() every frame, so holding one does
    // nothing. Use do_key() for those.
    fm_assert(k < key_NO_REPEAT);
    (*keys_)[k] = is_pressed;
}

void app::set_modifier_state(int mod, bool is_pressed)
{
    fm_assert((mod & ~kmod_mask) == 0);
    auto& mods = _driver->mods;
    mods = is_pressed ? mods | mod : mods & ~mod;
}

void app::set_mouse_button_state(u8 button, bool is_pressed)
{
    fm_assert(button != mouse_button_none);
    // do_mouse_up_down() compares for equality, so exactly one bit at a time.
    fm_assert((button & (button - 1)) == 0);
    auto& held = _driver->held_buttons;
    held = mouse_button(is_pressed ? held | button : held & ~button);
    // Same order as on_mouse_up_down(). do_mouse_up_down() does nothing at all in tests mode,
    // so the dispatcher is the only route a driver click has into a test.
    if (_editor->mode() == editor_mode::tests)
    {
        const mouse_button_event e = {
            .position = Vector2(cursor.pixel ? *cursor.pixel : Vector2i{}),
            .mods = _driver->mods,
            .button = mouse_button(button),
            .click_count = 1,
        };
        if (tests_handle_mouse_click(e, is_pressed))
            return;
    }
    do_mouse_up_down(button, is_pressed, _driver->mods);
}

void app::move_cursor_to(point pt)
{
    center_camera_on(pt);
    // center_camera_on() updates cursor.tile, but do_mouse_move() is the only route to
    // editor::on_mouse_move(), which is what fills tiles while a button is held.
    do_mouse_move(_driver->mods);
}

void app::scroll(i8 offset)
{
    do_mouse_scroll(offset);
}

void app::set_window_size(Vector2i size)
{
    M->resize_window(size);
    // pixel_to_point() subtracts window_size()/2, so the same pixel names a different world
    // point afterwards. update_cursor_tile() does no bounds check, so a stale cursor.tile is
    // silently wrong rather than empty.
    update_cursor_tile(cursor.pixel);
}

// `path` is borrowed for the whole pan. A coroutine frame copies the view and not the array
// behind it, so whatever owns the path has to outlive the co_await.
task app::pan_along_path(ArrayView<const point> path)
{
    fm_assert(!path.isEmpty());
    const auto n = (u32)path.size();
    const bool shorten = pgo_driver_use_short_scenes();
    const auto speed = shorten ? short_pan_speed : pan_speed;
    // A copy, unlike this function's own borrowed view. pgo::state is not scoped to the
    // coroutine, so a view left there dangles if the frame is ever abandoned mid-pan.
    _driver->route = Array<point>{InPlaceInit, path};

    // Where the last segment starts, so it ends on the goal rather than three quarters of the way
    // along. Rewinding to a whole waypoint can stop a leg short of it, and a leg averages 500 px,
    // so rewind by distance and land inside one.
    auto last_seg = n - 1;
    auto last_start = path[n - 1];
    for (float back = pan_segment_px; last_seg > 0; )
    {
        const auto d = path[last_seg] - path[last_seg-1];
        const auto len = Vector2(d).length();
        last_seg--;
        last_start = path[last_seg];
        if (len >= back)
        {
            last_start = point::normalize_coords(last_start, Vector2i(Vector2(d) * (1 - back/len)));
            break;
        }
        back -= len;
    }

    for (auto seg = 0u; seg < pan_segments; seg++)
    {
        const bool is_last = seg + 1 == pan_segments;
        auto i = is_last ? last_seg : seg * n / pan_segments;
        auto cur = is_last ? last_start : path[i];
        auto frames = shorten ? short_pan_segment_frames : pan_segment_frames;

        // The entries are waypoints and not steps -- maze2's 20705 px route is 35 of them, 590 px
        // apart -- so one a frame would still teleport the camera. Walk each leg of the polyline.
        while (frames > 0 && i + 1 < n)
        {
            const auto d = path[i+1] - cur;
            const auto steps = Math::max(1u, (u32)(Vector2(d).length()/speed));
            for (auto k = 1u; k <= steps && frames > 0; k++, frames--)
            {
                center_camera_on(point::normalize_coords(cur, d * (int)k / (int)steps));
                co_yield {};
            }
            i++;
            cur = path[i];
        }
    }

    _driver->route = {};
}

// The press and the release straddle a frame, so something renders with the button held and a
// handler that acts on one edge gets a frame to do it in before the other arrives.
task app::click_at_cursor(u8 button)
{
    set_mouse_button_state(button, true);
    co_yield {};
    set_mouse_button_state(button, false);
}

task app::click_at(point pt, u8 button)
{
    move_cursor_to(pt);
    co_await click_at_cursor(button);
}

void app::release_all_input()
{
    for (u32 b = 1; b <= mouse_button_x2; b <<= 1)
        if (_driver->held_buttons & b)
            set_mouse_button_state((u8)b, false);
    clear_keys();
    _driver->mods = 0;
    // A press that placed something returns early without reaching on_release(), so the drag
    // state can outlive every button being up.
    _editor->on_release();
}

point app::cursor_point()
{
    auto pt = cursor_state().point();
    fm_assert(pt);
    return *pt;
}

task app::press_and_hold(point pt, u8 button, u32 num_frames)
{
    move_cursor_to(pt);
    set_mouse_button_state(button, true);
    co_yield {num_frames};
    set_mouse_button_state(button, false);
}

task app::drag_along(point from, Vector2i step, u32 count, u8 button)
{
    fm_assert(count > 0);
    auto pt = from;
    move_cursor_to(pt);
    set_mouse_button_state(button, true);
    co_yield {};
    for (auto i = 1u; i < count; i++)
    {
        pt = pt + step*tile_size_xy;
        move_cursor_to(pt);
        co_yield {};
    }
    set_mouse_button_state(button, false);
}

task app::scene_modes()
{
    static constexpr key modes[] = {
        key_mode_none, key_mode_floor, key_mode_walls,
        key_mode_scenery, key_mode_vobj, key_mode_tests,
    };
    for (auto k : modes)
    {
        do_key(k);
        co_yield {};
    }

    // do_mouse_up_down() short-circuits every other mode while tests mode is active, so later
    // steps would silently place nothing.
    do_key(key_mode_none);
    fm_assert(_editor->mode() == editor_mode::none);
    co_yield {};

    static constexpr key toggles[] = {
        key_render_collision_boxes, key_render_clickables, key_render_vobjs, key_render_lightmap,
    };
    for (auto k : toggles)
    {
        do_key(k);
        co_yield {};
        do_key(k); // back to the startup state
        co_yield {};
    }

    // Ctrl+scroll is the only path to a Z level; without it do_mouse_scroll() returns early,
    // and shift instead of ctrl clamps the floor at ground level.
    constexpr u32 z_dwell_frames = 30;
    const auto z_dwell = pgo_driver_use_short_scenes() ? short_dwell_frames : z_dwell_frames;
    fm_assert_equal(0, (int)_z_level);
    set_modifier_state(kmod_ctrl, true);
    do_mouse_scroll(1);
    fm_assert_equal(1, (int)_z_level);
    co_yield {z_dwell};

    // Off draws only the current Z level, so it shows nothing until _z_level has moved
    fm_assert(_render_all_z_levels);
    do_key(key_render_all_z_levels);
    fm_assert(!_render_all_z_levels);
    co_yield {z_dwell};
    do_key(key_render_all_z_levels);
    fm_assert(_render_all_z_levels);
    co_yield {z_dwell};

    do_mouse_scroll(-1);
    set_modifier_state(kmod_ctrl, false);
    fm_assert_equal(0, (int)_z_level);
    co_yield {};

    // Modifiers are held state, and get_key_modifiers() has to report the driver's rather than
    // the physical keyboard's -- do_camera() feeds it into do_mouse_move() on every pan.
    fm_assert_equal(0, get_key_modifiers());
    set_modifier_state(kmod_ctrl, true);
    fm_assert_equal((int)kmod_ctrl, get_key_modifiers());
    set_modifier_state(kmod_shift, true);
    fm_assert_equal((int)(kmod_ctrl|kmod_shift), get_key_modifiers());
    co_yield {};
    set_modifier_state(kmod_ctrl, false);
    set_modifier_state(kmod_shift, false);
    fm_assert_equal(0, get_key_modifiers());
    co_yield {};
}

task app::inject_key_press(key k, u32 held_frames)
{
    const auto [code, mods] = keycode_for_key(k);
    M->inject_key(code, mods, true);
    co_yield {held_frames};
    M->inject_key(code, mods, false);
    co_yield {};
}

task app::inject_click(Vector2i pos, mouse_button button)
{
    M->inject_mouse_motion(pos, {}, 0);
    co_yield {};
    M->inject_mouse_button(button, pos, true);
    co_yield {};
    M->inject_mouse_button(button, pos, false);
    co_yield {};
}

task app::scene_input_events()
{
    const auto press = [&](key k, u32 held_frames) { return inject_key_press(k, held_frames); };
    // A camera pan or a mode switch is one frame of change, which at 60 Hz nobody watching can
    // see. Everything here dwells afterwards.
    constexpr u32 press_frames = 12, dwell_frames = 8;
    const auto shorten = pgo_driver_use_short_scenes();
    const auto pressed = shorten ? short_dwell_frames : press_frames;
    const auto dwell = shorten ? short_dwell_frames : dwell_frames;

    static constexpr key held[] = {
        key_camera_up, key_camera_left, key_camera_down, key_camera_right, key_camera_reset,
        key_left, key_right, key_up, key_down,
    };
    for (auto k : held)
        co_await press(k, pressed);

    static constexpr key one_shots[] = {
        key_rotate_tile, key_emit_timestamp, key_escape,
        key_mode_floor, key_mode_walls, key_mode_scenery, key_mode_vobj, key_mode_tests,
        key_mode_none,
    };
    for (auto k : one_shots)
    {
        co_await press(k, 1);
        co_yield {dwell};
    }

    static constexpr key toggles[] = {
        key_render_collision_boxes, key_render_clickables, key_render_vobjs, key_render_lightmap,
        key_render_all_z_levels,
    };
    for (auto k : toggles)
    {
        co_await press(k, 1);
        co_yield {dwell};
        co_await press(k, 1);
        co_yield {dwell};
    }

    co_await press(key_noop, 1);
    co_await press(key_COUNT, 1);

    co_await inject_click({0, 0}, mouse_button_left);
    co_await press(key_escape, 1);
    co_yield {dwell};
    co_await inject_click(M->window_size()/2, mouse_button_left);
    co_await press(key_escape, 1);
    co_yield {dwell};

    M->inject_mouse_scroll(M->window_size()/2, {0, 1});
    co_yield {dwell};
    M->inject_mouse_scroll(M->window_size()/2, {0, -1});
    co_yield {dwell};

    co_await press(key_mode_none, 1);
    fm_assert(_editor->mode() == editor_mode::none);
}

task app::scene_popup_target()
{
    fm_assert(_popup_target.target == popup_target_type::none);
    do_set_mode(editor_mode::none);
    auto& w = M->world();
    auto C = ensure_player_character(w);
    fm_assert(C);
    // scene_input_events leaves it mid-stride, and dest.center() is transparent on a walk frame
    C->frame = 0;

    center_camera_on(C->position());
    co_yield {};

    const auto pixel = sprite_center_pixel(*this, *C);
    co_await inject_click(pixel, mouse_button_right);

    fm_assert(_popup_target.target == popup_target_type::scenery);
    fm_assert_equal(C->id, _popup_target.id);
    fm_assert(cursor.in_imgui);

    co_await inject_key_press(key_escape, 1);
    fm_assert(_popup_target.target == popup_target_type::none);
    fm_assert_equal(object_id{}, _popup_target.id);
    fm_assert(!_pending_popup);
    co_yield {};
    fm_assert(!cursor.in_imgui);
    // SDL's offscreen driver creates no system cursors, so cursor() reports Arrow there.
    if (StringView{SDL_GetCurrentVideoDriver()} != "offscreen"_s)
        fm_assert(M->application().cursor() == Platform::Sdl2Application::Cursor::Hand);

    // Covers every inspect_object_subtype() branch, and fills max_inspectors exactly
    constexpr chunk_coords_ ch{0, 0, 0};
    const auto place = [&](StringView name, u8 x) {
        auto proto = loader.scenery(name);
        return w.make_scenery(w.make_id(), {ch, local_coords{x, u8{1}}}, move(proto))->id;
    };
    const object_id ids[] = {
        C->id,
        place("door1"_s, 1),
        place("table1"_s, 2),
        w.make_object<light>(w.make_id(), {ch, local_coords{3, 1}}, light_proto{})->id,
        w.make_object<hole>(w.make_id(), {ch, local_coords{4, 1}}, hole_proto{})->id,
        place("bench1"_s, 5),
        place("chair1"_s, 6),
        place("shelf1"_s, 7),
    };

    constexpr u32 stagger_frames = 15, hold_frames = 90, short_hold_frames = 1;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto dpi = M->dpi_scale();
    const auto place_window = [&](u32 i) {
        char id_buf[10], name[sizeof id_buf + 3];
        entity_inspector_name(id_buf, ids[i]);
        std::snprintf(name, sizeof name, "###%s", id_buf);
        auto* win = ImGui::FindWindowByName(name);
        fm_assert(win);
        ImGui::SetWindowPos(win, {60*dpi[0] + 46*dpi[0]*(float)i,
                                  60*dpi[1] + 26*dpi[1]*(float)i}, 0);
    };
    // draw_inspector() runs ahead of driver_tick(), so a window exists only the frame after
    // its add_inspector().
    if (shorten)
    {
        for (auto id : ids)
            add_inspector({ .id = id, .target = popup_target_type::scenery, });
        co_yield {};
        for (auto i = 0u; i < array_size(ids); i++)
            place_window(i);
    }
    else
        for (const auto& [i, id] : enumerate(ids))
        {
            add_inspector({ .id = id, .target = popup_target_type::scenery, });
            co_yield {};
            place_window(i);
            co_yield {stagger_frames};
        }
    fm_assert_equal(array_size(ids), inspectors.size());

    co_yield {shorten ? short_hold_frames : hold_frames};

    kill_inspectors();
    co_yield {};
    fm_assert(inspectors.isEmpty());
}

task app::scene_door()
{
    do_set_mode(editor_mode::none);
    auto& w = M->world();

    auto proto = loader.scenery("door1");
    fm_assert(proto.scenery_type() == scenery_type::door);
    const global_coords coord{chunk_coords_{0, 0, 0}, local_coords{8, 8}};
    auto obj = w.make_scenery(w.make_id(), coord, move(proto));
    fm_assert(obj && obj->scenery_type() == scenery_type::door);
    auto& door = static_cast<door_scenery&>(*obj);
    fm_assert(door.interactive);

    // Long enough on either side of the click to see the door shut, swing, and stand open.
    constexpr u32 dwell_frames = 45;
    const auto dwell = pgo_driver_use_short_scenes() ? short_dwell_frames : dwell_frames;

    center_camera_on(obj->position());
    co_yield {dwell};

    const auto nframes = (int)door.atlas->info().nframes;
    const auto frame0 = door.frame;
    fm_assert(!door.active);

    co_await inject_click(sprite_center_pixel(*this, *obj), mouse_button_left);

    fm_assert(door.active);
    fm_assert(frame0 == 0 ? door.frame > frame0 : door.frame < frame0);

    const auto budget = Second * (u64)nframes * 4 / door.atlas->info().fps;
    for (const auto dt0 = M->world().game_time(); door.active && M->world().game_time() - dt0 < budget; )
        co_yield {};

    fm_assert(!door.active);
    fm_assert(door.frame == 0 || door.frame == nframes-1);
    fm_assert_equal(false, door.closing);

    co_yield {dwell};
}

task app::scene_vobj_click()
{
    do_set_mode(editor_mode::none);
    fm_assert(!_render_clickables);
    fm_assert(_render_vobjs);
    fm_assert(_popup_target.target == popup_target_type::none);
    auto& w = M->world();

    const global_coords coord{chunk_coords_{0, 0, 0}, local_coords{8, 8}};
    const auto light_id = w.make_object<light>(w.make_id(), coord, light_proto{})->id;
    center_camera_on(point{coord, {}});
    co_yield {};

    const auto pixel = sprite_center_pixel(*this, *w.find_object(light_id));
    fm_assert(find_clickable_scenery(pixel + Vector2i{30, 0}) != light_id);

    co_await inject_click(pixel, mouse_button_right);
    fm_assert(_popup_target.target == popup_target_type::scenery);
    fm_assert_equal(light_id, _popup_target.id);
    co_await inject_key_press(key_escape, 1);
    fm_assert(_popup_target.target == popup_target_type::none);
    fm_assert(!_pending_popup);

    co_await inject_click(pixel, mouse_button_left);
    fm_assert(w.find_object(light_id));
    fm_assert(_popup_target.target == popup_target_type::none);

    do_key(key_render_clickables);
    fm_assert(_render_clickables);
    co_yield {};
    bool listed = false;
    for (const auto& c : M->clickable_scenery())
        if (c.id == light_id)
            listed = true;
    fm_assert(listed);
    fm_assert_equal(light_id, find_clickable_scenery(pixel));
    do_key(key_render_clickables);
    fm_assert(!_render_clickables);

    const global_coords coord2{chunk_coords_{0, 0, 0}, local_coords{10, 8}};
    const auto table_id = w.make_scenery(w.make_id(), coord2, scenery_proto(loader.scenery("table1")))->id;
    center_camera_on(point{coord2, {}});
    co_yield {};

    // The vobj pick takes lights whose bbox holds the cursor and never scenery.
    const auto light2_id = w.make_object<light>(w.make_id(), coord2, light_proto{})->id;
    const auto light3_id = w.make_object<light>(w.make_id(), coord2, light_proto{})->id;
    const auto& light2 = *w.find_object(light2_id);
    const auto cl2 = clickable_for_object(light2, M->drawn_window_size(), M->drawn_camera_offset());
    fm_assert(cl2);
    do_set_mode(editor_mode::vobj);
    fm_assert(!_editor->current_vobj_editor()->is_anything_selected());
    co_await inject_click(cl2->dest.center(), mouse_button_middle);
    fm_assert(!w.find_object(light2_id));
    fm_assert(!w.find_object(light3_id));
    fm_assert(w.find_object(table_id));
    fm_assert(w.find_object(light_id));

    do_set_mode(editor_mode::none);
    co_yield {};
}

task app::scene_ground_editor()
{
    do_set_mode(editor_mode::floor);
    auto* ed = _editor->current_ground_editor();
    fm_assert(ed);

    static constexpr chunk_coords_ chunks[] = {
        {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {-1, 0, 0}, {0, -1, 0},
        {1, 1, 0}, {-1, 1, 0}, {-1, -1, 0}, {1, -1, 0},
    };
    // The driver fills chunk 0 with floor-tiles, which would hide that atlas's variants.
    auto& c0 = M->world()[chunks[0]];
    for (auto k = 0u; k < TILE_COUNT; k++)
        c0.set_ground(k, tile_image_proto{});
    c0.mark_ground_modified();

    u32 n = 0, a = 0;
    const auto shorten = pgo_driver_use_short_scenes();

    for (auto [name, cell] : ed->items())
    {
        fm_assert(cell.atlas);

        const auto variants = (u32)cell.atlas->num_tiles();
        for (auto v = 0u; v < variants; v++)
        {
            ed->select_tile(cell.atlas, v);
            fm_assert(ed->is_anything_selected());
            fm_assert(ed->is_atlas_selected(cell.atlas));
            fm_assert(ed->is_tile_selected(cell.atlas, v));
            if (shorten && v > 0)
                continue;

            const point pt{{chunks[a % array_size(chunks)], ground_pattern_cell(a, v % (u32)TILE_COUNT)}, {}};
            move_cursor_to(pt);
            fm_assert_equal(pt, cursor_point());
            if (n == 0)
            {
                ImGui::SetNextFrameWantCaptureMouse(true);
                ImGui::SetNextFrameWantCaptureKeyboard(true);
                co_yield {};
                const auto camera = M->shader().camera_offset();
                const auto [code, mods] = keycode_for_key(key_camera_left);
                M->inject_key(code, mods, true);
                M->inject_mouse_button(mouse_button_left, M->window_size()/2, true);
                co_yield {};
                fm_assert_equal(camera, M->shader().camera_offset());
                fm_assert(!c0[pt.local()].ground().atlas);
                fm_assert(!_editor->is_dragging());
                M->inject_key(code, mods, false);
                M->inject_mouse_button(mouse_button_left, M->window_size()/2, false);
                co_yield {};
                ed->select_tile(cell.atlas, v);
            }
            // click_at() suspends between press and release, so there is no separate pause.
            co_await click_at(pt, mouse_button_left);
            auto* c = M->world().at(pt.chunk3());
            fm_assert(c);
            auto t = (*c)[pt.local()];
            fm_assert(t.ground().atlas == &*cell.atlas);
            fm_assert_equal(v, (u32)t.ground().variant);
            n++;
        }

        ed->select_tile_permutation(cell.atlas);
        fm_assert(ed->is_permutation_selected(cell.atlas));
        // get_selected_perm() pops one variant and only reshuffles once the array runs dry, so
        // it takes more than num_tiles() calls to reach the fisher_yates branch a second time.
        for (auto i = 0u; i < variants + 2; i++)
            fm_assert(ed->get_selected());
        a++;
        co_yield {};
    }

    fm_assert(n > 0);
    ed->clear_selection();
    fm_assert(!ed->is_anything_selected());
    co_yield {};
}

// Proves three things at once: a button survives across co_yield, a sub-task's yields pass
// through the caller with the frame count intact, and the drag actually painted the world.
task app::scene_drag_paint()
{
    do_set_mode(editor_mode::walls);
    auto* ed = _editor->current_wall_editor();
    fm_assert(ed);

    fm_assert(!ed->items().empty());
    const auto& cell = ed->items().begin()->second;
    auto atlas = cell.atlas;
    fm_assert(atlas);
    ed->select_item(cell);
    fm_assert(ed->is_item_selected(cell));

    // check_snap() ignores mods for walls and derives the axis from the rotation, so a north
    // wall must be dragged east and a west wall south for the run to stay on one line.
    static constexpr struct { enum rotation r; Vector2i step; } runs[] = {
        { rotation::N, {1, 0} },
        { rotation::W, {0, 1} },
    };

    constexpr u32 count = 8, short_count = 3;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto n = shorten ? short_count : count;
    auto& w = M->world();

    for (const auto& [r, step] : runs)
    {
        ed->set_rotation(r);
        fm_assert(ed->rotation() == r);

        const point from{{{0, 0, 0}, {2, 2}}, {}};
        const auto frames_before = _driver->frames_run;
        for (const auto& p : drag_along(from, step, n, mouse_button_left))
        {
            // A held button must survive the suspension; that is what makes a drag a drag.
            fm_assert(_driver->held_buttons == mouse_button_left);
            co_yield p;
        }
        // One frame per point, so the sub-task's pauses reached the runner unscaled.
        fm_assert_equal(n, _driver->frames_run - frames_before);
        fm_assert(_driver->held_buttons == mouse_button_none);

        for (auto i = 0u; i < n; i++)
        {
            const auto pt = from + step*(int)i*tile_size_xy;
            // at(), not operator[]: an assertion that lazily creates the chunk it's checking
            // would pass even if the drag never reached this tile.
            auto* c = w.at(pt.chunk3());
            fm_assert(c);
            auto t = (*c)[pt.local()];
            const auto got = r == rotation::N ? t.wall_north_atlas() : t.wall_west_atlas();
            fm_assert(got == &*atlas);
        }
        co_yield {};
    }

    ed->clear_selection();
    fm_assert(!ed->is_anything_selected());
    do_set_mode(editor_mode::none);
    co_yield {};

    // The drag above only ever yields {1}, so it never showed that a multi-frame pause
    // survives delegation. A sub-task's count must reach the runner unscaled: not collapsed
    // to one frame, and not multiplied by the outer loop.
    {
        constexpr u32 held = 30, short_held = 2;
        const auto hold = shorten ? short_held : held;
        const point pt{{{0, 0, 0}, {4, 4}}, {}};
        const auto before = _driver->frames_run;
        co_await press_and_hold(pt, mouse_button_left, hold);
        fm_assert_equal(hold, _driver->frames_run - before);
        fm_assert(_driver->held_buttons == mouse_button_none);
    }
    co_yield {};
}

task app::scene_benchmark()
{
    populate_scene_benchmark();
    co_yield {};

    if (pgo_driver_use_short_scenes())
    {
        // In world chunks, screen right is +x-y and down is +x+y.
        static constexpr Vector2i jumps[] = { {2, -2}, {2, 2}, {-2, 2}, {-2, -2}, };
        auto& shader = M->shader();
        const auto off0 = shader.camera_offset();
        Vector2i pos;
        for (auto j : jumps)
        {
            pos += j;
            const auto px = tile_shader::projectʹ(Vector3i{pos * chunk_size<Vector2i>, 0});
            shader.set_camera_offset(off0 - Vector2d(px)/2);
            co_yield {};
        }
        fm_assert(shader.camera_offset() == off0);
    }
    else
    {
        static constexpr key pans[] = {
            key_camera_right, key_camera_down, key_camera_left, key_camera_up,
        };
        for (auto k : pans)
        {
            const auto off0 = M->shader().camera_offsetʹ();
            set_key_state(k, true);
            co_yield {60};
            set_key_state(k, false);
            fm_assert(M->shader().camera_offsetʹ() != off0);
            co_yield {};
        }
    }
}

task app::scene_clickables()
{
#ifdef FM_NO_DEBUG3
    constexpr auto hold_dt = Second*5;
#else
    // The hold counts fixed 60 Hz ticks, and Debug draws this scene at a few frames a second.
    constexpr auto hold_dt = Second/2;
#endif
    const auto hold = pgo_driver_use_short_scenes() ? short_hold_dt : hold_dt;
    auto& w = M->world();
    do_set_mode(editor_mode::none);
    center_camera_on(ensure_player_character(w)->position());
    populate_scene_clickables();

    unsigned calls = 0, chunks = 0;
    for (const auto ch : M->get_draw_bounds(_chunk_bounds_array, {}))
        if (const auto* c = w.at(ch))
        {
            calls += (unsigned)c->objects().size();
            chunks++;
        }
    fm_debug("clickables: %u clickable_for_object calls per pick over %u chunks", calls, chunks);

    do
        co_yield {};
    while (M->world().game_time() < hold);
}

// Game time restarts at zero on the tick populate runs, so the hold counts from a built world.
task app::scene_torture_flat()
{
    constexpr auto hold_dt = Second*5;
    const auto hold = pgo_driver_use_short_scenes() ? short_hold_dt : hold_dt;
    populate_scene_benchmark();
    do
        co_yield {};
    while (M->world().game_time() < hold);
}

task app::scene_torture_all_z()
{
    constexpr auto hold_dt = Second*5;
    const auto hold = pgo_driver_use_short_scenes() ? short_hold_dt : hold_dt;
    populate_scene_benchmark_all_z();
    do
        co_yield {};
    while (M->world().game_time() < hold);
}

task app::hold_for(Ns dt)
{
    const auto t0 = M->world().game_time();
    do
        co_yield {};
    while (M->world().game_time() - t0 < dt);
}

task app::scene_overlays()
{
    constexpr auto lead_in_dt = Second*2, overlay_dt = Second;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto lead_in = shorten ? short_hold_dt : lead_in_dt;
    const auto hold = shorten ? short_hold_dt : overlay_dt;

    fm_assert(!_render_bboxes);
    fm_assert(!_render_clickables);
    fm_assert(_render_vobjs);
    fm_assert(_render_all_z_levels);
    fm_assert_equal(0, (int)_z_level);

    do_set_mode(editor_mode::none);
    auto& w = M->world();
    constexpr chunk_coords_ ch0{0, 0, 0}, ch1{0, 0, 1};
    const auto place = [&](StringView name, chunk_coords_ ch, u8 x, u8 y, Vector2b offset = {}) {
        auto proto = loader.scenery(name);
        proto.offset = offset;
        w.make_scenery(w.make_id(), {ch, local_coords{x, y}}, move(proto));
    };
    place("table1"_s, ch0, 8, 8);
    place("stool1"_s, ch0, 9, 7);
    w.make_object<light>(w.make_id(), {ch0, local_coords{6, 8}}, light_proto{});
    w.make_object<hole>(w.make_id(), {ch0, local_coords{11, 8}}, hole_proto{});
    center_camera_on(point{pgo::tile_at(8, 8), {}});
    co_yield {};

    co_await hold_for(lead_in);

    do_key(key_render_collision_boxes);
    fm_assert(_render_bboxes);
    place("chair1"_s, ch0, 7, 8, {-20, 14});
    co_await hold_for(hold);

    do_key(key_render_clickables);
    fm_assert(_render_clickables);
    place("bench1"_s, ch0, 10, 9);
    co_await hold_for(hold);

    do_key(key_render_vobjs);
    fm_assert(!_render_vobjs);
    place("shelf1"_s, ch0, 7, 10);
    co_await hold_for(hold);

    do_key(key_render_all_z_levels);
    fm_assert(!_render_all_z_levels);
    auto wall = loader.wall_atlas("concrete1", loader_policy::warn);
    auto& c1 = w[ch1];
    c1.set_wall_north(local_coords{8, 8}, { wall, (variant_t)-1 });
    c1.mark_modified();
    place("drawers1"_s, ch1, 8, 8);
    co_await hold_for(hold);

    // Ctrl+scroll is the only path to a Z level. The driver aborts if ctrl is still held when the
    // scene ends, so it is released together with the scroll back.
    set_modifier_state(kmod_ctrl, true);
    do_mouse_scroll(1);
    fm_assert_equal(1, (int)_z_level);
    co_await hold_for(hold*2);

    do_mouse_scroll(-1);
    set_modifier_state(kmod_ctrl, false);
    fm_assert_equal(0, (int)_z_level);
    do_key(key_render_all_z_levels);
    fm_assert(_render_all_z_levels);
    co_await hold_for(hold);

    do_key(key_render_collision_boxes);
    do_key(key_render_clickables);
    do_key(key_render_vobjs);
    fm_assert(!_render_bboxes);
    fm_assert(!_render_clickables);
    fm_assert(_render_vobjs);
    co_await hold_for(hold);
}

task app::scene_walk()
{
    // The generator puts the player on the corridor's north end, on the first passable column.
    // Baffles alternate sides down the corridor, so the route weaves between the columns either
    // side of them rather than running straight; the goal column is clear of the last one.
    constexpr u8 col = pgo::walk_corridor_tile + 1;
    // The corridor is the same length and the search is the same search; this only decides how
    // many frames the critter spends covering it.
    constexpr float speed_mult = 3, short_speed_mult = 6;
    const auto mult = pgo_driver_use_short_scenes() ? short_speed_mult : speed_mult;
    constexpr u32 poll_frames = 15, max_polls = 400;
    populate_scene_benchmark_walkable(pgo::walk_corridor_width);
    auto& w = M->world();
    auto C = ensure_player_character(w);
    co_yield {};

    const auto from = C->position();
    // update_world() only updates objects inside get_draw_bounds(), so an off-screen critter
    // never has its script ticked at all.
    center_camera_on(from);
    const auto to = point{chunk_coords_{0, pgo::walk_chunk_max, 0},
                          local_coords{col, TILE_MAX_DIM-3}, {}};
    const auto dist = point::distance(from, to)*2 + chunk_size_xy;
    auto res = M->astar().Dijkstra(w, from, to, dist, C->circumscribed_bbox_size(),
                                   Search::blocks_all_but(C->id));
    // A search that gives up still returns the route to the closest node it reached, so
    // empty() stays false and the walk below runs that route to its end and reports success.
    if (!res.is_found())
    {
        ERR << "driver: no path" << from << "->" << cat(to, ",")
            << "closest" << res.distance() << "px over" << res.size() << "waypoints";
        fm_abort("%s", "walk: no path");
    }
    // res is moved into the script below, so the copy the overlay draws has to be taken first.
    auto& D = *_driver;
    D.route = Array<point>{InPlaceInit, res.path()};

    C->speed *= mult;
    C->script.do_reassign(critter_script::make_walk_script(move(res)), move(C));

    const auto n = (u32)D.route.size();
    const auto goal = D.route[n-1];
    fm_assert_equal(to, goal);
    float route_len = 0;
    for (const auto& [a, b] : pairwise(D.route))
        route_len += (float)point::distance(a, b);

    // The script moves the critter from update() and reports no completion, so watch for the
    // position going quiet instead.
    auto last = from;
    u32 polls = 0;
    for (; polls < max_polls; polls++)
    {
        co_yield {poll_frames};
        auto Cʹ = w.find_object<critter>(_character_id);
        fm_assert(Cʹ);
        const auto pos = Cʹ->position();
        if (pos == last)
            break;
        last = pos;
        center_camera_on(pos);
    }
    D.route = {};

    fm_assert(polls < max_polls);
    // The poll loop exits the first time the position stops changing, so a critter wedged against
    // a corridor wall ends it just as quietly as one that arrived. walk_path only reports done
    // standing on the last waypoint, so anything short of it means a move came back blocked.
    fm_assert_equal(goal, last);
    // route against straight is what says the baffles are being walked around, not through.
    fm_debug("walk: %ux speed, %u waypoints, route %.0f px over %.0f straight, %u polls",
             (u32)mult, n, (double)route_len,
             (double)point::distance(from, to), polls);
}

// Driven by the key bitmask, not a script: move_toward() reports blocked and gives up, so only
// this path slides in update_movement_1().
task app::scene_slide()
{
    constexpr u32 poll_frames = 10, max_polls = 200;

    populate_scene_slide(true);
    auto& w = M->world();
    auto C = ensure_player_character(w);
    co_yield {};

    const auto from = C->position();
    // Same draw-bounds trap as scene_walk.
    center_camera_on(from);
    // arrows_to_dir() is screen-space: Left alone is world SW, a world cardinal needs two keys.
    set_key_state(key_left, true);

    auto last = from;
    u32 polls = 0;
    for (; polls < max_polls; polls++)
    {
        co_yield {poll_frames};
        auto Cʹ = w.find_object<critter>(_character_id);
        fm_assert(Cʹ);
        const auto pos = Cʹ->position();
        if (pos == last)
            break;
        last = pos;
        center_camera_on(pos);
    }
    set_key_state(key_left, false);
    co_yield {};

    const auto corner = point{pgo::tile_at(pgo::slide_corner_x, pgo::slide_corner_y), {}};
    const auto off = point::distance(last, corner);
    // Running the poll out means it never wedged, which is the failure the layout has to avoid.
    fm_assert(polls < max_polls);
    fm_assert(off < tile_size_xy);
    fm_debug("slide: %u polls, %u px walked, ended %u px from the corner",
             polls, point::distance(from, last), off);
}

// The maze's own check, kept apart from scene_raycast because it never had anything to do with
// it. Dijkstra<1> prints len/len0/ratio: a ratio near 1 would mean the carve left a straight shot
// open and the dead ends cost A* nothing.
task app::scene_maze1()
{
    // A tour of the four corner cells rather than one diagonal. Each leg is a search in its own
    // right, and the two that run along an edge have the shortest straight line against the same
    // snake corridor, so Search::octile tells A* the least about those.
    constexpr u32 num_legs = 4;

    populate_scene_maze1();
    auto& w = M->world();
    auto C = ensure_player_character(w);
    center_camera_on(C->position());
    co_yield {};

    for (auto leg = 0u; leg < num_legs; leg++)
    {
        const auto from = maze_corner(leg), to = maze_corner(leg + 1);
        // Every cell walked once bounds the true path; the ratio never gets near that.
        const auto max_dist = point::distance(from, to) * 41;
        auto res = M->astar().Dijkstra<1>(w, from, to, max_dist, C->circumscribed_bbox_size(),
                                          Search::blocks_all_but(C->id));
        // Same partial-route trap as scene_walk.
        if (!res.is_found())
        {
            ERR << "driver: maze1 has no path" << from << "->" << cat(to, ",")
                << "closest" << res.distance() << "px over" << res.size() << "waypoints";
            fm_abort("%s", "maze1: unroutable");
        }

        // The search is the whole scene, so without this it renders two frames several seconds
        // apart and the window reads as hung. Panning the route also runs the draw path across
        // the world that was just searched, which one centered frame never does.
        co_await pan_along_path(res.path());
    }
}


task app::scene_raycast()
{
    // A ray over a field of small pins (see generate_raycast_pins). What this measures is a
    // collider the DDA's cell rectangle catches and ray_aabb_intersection then rejects, so the ray
    // has to pass near things without meeting them head-on. pin_pitch is sized against the longest
    // radius below; shortening that without the pitch stops every ray in the first tile.
    //
    // Several radii rather than one. Collisions along a ray go as its length, so a quarter-chunk
    // ray mostly gets through while a full-chunk one mostly stops. Those are different paths
    // through the DDA and one radius only ever shows one of them. They live in pgo-scenes.hpp
    // because the pin field is sized against the longest of them from another file.
    constexpr u32 num_sampled = 64;
    // Driving the raycast test instead cost a frame per ray, and the profile came out mostly
    // swap and ImGui. The scene runs raycast_with_diag() itself, so the batch size is its own
    // choice rather than the test's queue depth, and driver_draw_overlay() draws all of them.
    constexpr u32 rays_per_frame = pgo::max_rays_per_frame;
    constexpr u32 short_waypoint_stride = 64;
    const u32 wp_stride = pgo_driver_use_short_scenes() ? short_waypoint_stride : 1;

    populate_scene_raycast_pins();
    auto& w = M->world();
    auto C = ensure_player_character(w);
    const auto from = C->position();
    center_camera_on(from);
    Pass::Pool pool{raycast_params};

    // The distinct integer endpoints on the circle, in angular order. Sampling 8*r evenly spaced
    // angles -- one per pixel of circumference -- both repeats and misses: a fifth of the samples
    // land on the previous sample's pixel and cast an identical ray, while a sixth of the pixels
    // the circle passes through are never sampled at all. Stepping the angle finer and keeping
    // only the changes fixes both, and gives an exact count to batch frames against. 0.15 px
    // finds 99.8% of what 0.125 px does for a sixth of the trig.
    constexpr float waypoint_step_px = .15f;
    constexpr auto tau = 2.f * Math::Constants<float>::pi();
    const auto num_steps = [](int ray_len) { return (u32)((float)(8*ray_len) / waypoint_step_px); };
    const auto build_waypoints = [&](int ray_len) {
        const auto n = num_steps(ray_len);
        const auto step = tau / (float)n;
        Array<Vector2i> out;
        arrayReserve(out, 8*(u32)ray_len);
        for (auto i = 0u; i < n; i++)
        {
            const auto theta = Rad{(float)i * step};
            const auto pt = Vector2i(Vector2{Math::cos(theta), Math::sin(theta)} * (float)ray_len);
            if (out.isEmpty() || pt != out.back())
                arrayAppend(out, pt);
        }
        // The walk closes on the pixel it started from.
        if (out.size() > 1 && out.back() == out.front())
            arrayRemoveSuffix(out, 1);
        return out;
    };

    u32 num_pins = 0;
    for (auto& c : w.chunks())
        num_pins += (u32)c.objects().size();
    num_pins--; // the player

    // A cursor is allowed past the window edge -- the bounds test lives in on_mouse_up_down(),
    // which the driver bypasses. The rays take the cursor out of the viewport on their own at this radius; this
    // states the property in one place instead of leaving it incidental.
    const auto win = M->window_size();
    const auto far_away = point::normalize_coords(from, Vector2i{4*chunk_size<int>});
    set_cursor_at(far_away);
    (void)cursor_point();
    {
        const auto px = point_to_pixelʹ(far_away);
        fm_assert(px.x() < 0 || px.y() < 0 || px.x() >= win.x() || px.y() >= win.y());
    }

    auto& D = *_driver;
    // Waypoint zero of every radius, since cos 0 is 1 and sin 0 is 0.
    set_cursor_at(point::normalize_coords(from, Vector2i{pgo::raycast_radii[0], 0}));
    co_yield {};

    u32 num_rays = 0, total_frames = 0;
    const auto frame0 = w.frame_no();

    const auto cast = [&](u32 k, Vector2i offset) {
        const auto to = point::normalize_coords(from, offset);
        // Nothing reads the cursor here any more, but moving it to each ray's endpoint exercises the
        // editor's own pixel_to_point() path, and it keeps the pointer on the ray.
        set_cursor_at(to);
        // Asserts the cursor resolved to a world point.
        (void)cursor_point();
        num_rays++;
        D.rays[k] = raycast_with_diag(D.diags[k], w, from, to, C->id, pool, Search::never_continue);
    };

    for (const auto ray_len : pgo::raycast_radii)
    {
        const auto wp = build_waypoints(ray_len);
        const auto n = (u32)wp.size();
        // raycast_test keeps its result in an anonymous namespace, so a sample run here is the
        // only way to know the field obstructs at all. Both extremes are wrong: too few hits means
        // the pins are too sparse to be in the way, too many that they are a wall and no ray gets
        // walked.
        u32 sampled_hits = 0;
        float mean_dist = 0;
        for (auto i = 0u; i < num_sampled; i++)
        {
            const auto to = point::normalize_coords(from, wp[i * n/num_sampled]);
            const auto r = raycast(w, from, to, C->id, pool, Search::never_continue);
            sampled_hits += !r.success;
            mean_dist += (float)point::distance(from, r.success ? to : r.collision);
        }
        mean_dist /= (float)num_sampled;
        fm_assert(sampled_hits >= num_sampled/8);
        // A hit count alone cannot tell a field that is in the way from one that is a wall, and it
        // has to be retuned whenever the pin size moves. How far a ray gets says both directly.
        fm_assert(mean_dist >= tile_size_xy*2 && mean_dist <= (float)ray_len);

        // One sector per ray of the batch, so the spokes stay 2*pi/32 apart whatever the radius.
        // The waypoint count no longer divides, so the frames whose offset runs off the end of
        // the last sector are one ray short.
        const auto m = (n + wp_stride - 1) / wp_stride;
        const auto num_frames = (m + rays_per_frame - 1) / rays_per_frame;
        const auto stride = frame_stride(num_frames);
        const auto rays0 = num_rays;

        for (auto f = 0u; f < num_frames; f++)
        {
            const auto off = f*stride % num_frames;
            u32 k = 0;
            for (auto j = 0u; j < rays_per_frame; j++)
            {
                const auto idx = scene_raycast_ray_order == ray_order::spokes ? j*num_frames + off
                                                                              : f*rays_per_frame + j;
                if (idx >= m)
                    continue;
                cast(k++, wp[idx * wp_stride]);
            }
            D.num_rays = k;
            co_yield {};
        }
        total_frames += num_frames;
        // Each of the m waypoints cast exactly once, whichever order they went out in.
        fm_assert_equal(m, num_rays - rays0);
        const auto advance = scene_raycast_ray_order == ray_order::spokes ? stride : rays_per_frame;
        fm_debug("raycast: %u rays around a %d px circle of %u waypoints in %u frames, "
                 "%.2f deg/frame, %u/%u sampled rays hit at %.0f px mean",
                 m, ray_len, n, num_frames, 360.*advance/m, sampled_hits, num_sampled,
                 (double)mean_dist);
    }

    constexpr u32 spin_frames = 155, short_spin_frames = 3;
    const auto spin = pgo_driver_use_short_scenes() ? short_spin_frames : spin_frames;
    constexpr int spin_r1 = 5*tile_size_xy/4;
    const auto spin_r0 = pgo::raycast_radii[array_size(pgo::raycast_radii)-1];
    const auto spin_rays0 = num_rays;
    // Starts where the circles' last revolution ended.
    float theta = 0;
    u32 revs = 0, skipped = 0;
    // (0, 0) is never on the circle, so the first ray is kept.
    Vector2i prev;
    for (auto f = 0u; f < spin; f++)
    {
        const auto t = (float)(f+1) / (float)spin;
        const auto ray_len = (int)Math::round((float)spin_r0 - (float)(spin_r0 - spin_r1) * t*t);
        const auto step = tau / (float)num_steps(ray_len);
        u32 k = 0;
        while (k < rays_per_frame)
        {
            const auto pt = Vector2i(Vector2{Math::cos(Rad{theta}), Math::sin(Rad{theta})} * (float)ray_len);
            theta += step;
            if (pt == prev)
                continue;
            prev = pt;
            // Counts distinct points, as the circles' stride does. About 7 angle steps make one.
            if (++skipped < wp_stride)
                continue;
            skipped = 0;
            cast(k++, pt);
        }
        if (theta >= tau)
        {
            theta -= tau;
            revs++;
        }
        D.num_rays = k;
        co_yield {};
    }
    total_frames += spin;
    fm_assert(revs >= 1);
    fm_debug("raycast: %u rays spiralling from %d to %d px in %u frames, %u revolutions",
             num_rays - spin_rays0, spin_r0, spin_r1, spin, revs);

    D.num_rays = 0;
    fm_assert_equal((u64)total_frames, w.frame_no() - frame0);

    fm_debug("raycast: %u rays over %u radii in %s batches of %u, %u pins",
             num_rays, (u32)array_size(pgo::raycast_radii),
             scene_raycast_ray_order == ray_order::spokes ? "spoke" : "radar", rays_per_frame, num_pins);
    co_yield {};
}


task app::scene_maze2()
{
    populate_scene_maze2();
    auto& w = M->world();
    auto C = ensure_player_character(w);
    // The populator parks the critter in the middle cell. These two are the graph diameter, which
    // is the search the scene exists to profile.
    const auto from = maze2_start();
    center_camera_on(from);
    co_yield {};

    const auto to = maze2_goal();
    const auto max_dist = point::distance(from, to) * 17;
    auto res = M->astar().Dijkstra<1>(w, from, to, max_dist, C->circumscribed_bbox_size(),
                                      Search::blocks_all_but(C->id));
    // Same partial-route trap as scene_walk.
    if (!res.is_found())
    {
        ERR << "driver: maze2 has no path" << from << "->" << cat(to, ",")
            << "closest" << res.distance() << "px over" << res.size() << "waypoints";
        fm_abort("%s", "maze2: unroutable");
    }

    // The search is the whole scene, so without this it renders two frames several seconds apart
    // and the window reads as hung. Panning the route also runs the draw path across the world
    // that was just searched, which one centered frame never does.
    co_await pan_along_path(res.path());
}

// The maps of floormat-benchmark's Dijkstra_Rooms/Braid/Prim, side by side. Each is searched
// between its endpoints with a max_dist that prunes nothing.
task app::scene_maze3()
{
    using mazes::kind;
    constexpr auto n = (u32)kind::COUNT;
    auto& w = M->world();
    auto& pool = M->astar().pool_registry().pass_pool(Pass::Params{astar::default_div_size, mazes::bbox_size, pass_mode::pass});
    mazes::route routes[n];
    for (auto k = 0u; k < n; k++)
    {
        const auto x = (i16)(k*(u32)(mazes::map_chunks + 1));
        routes[k] = mazes::build(w, kind(k), chunk_coords_{x, 0, 0}, pool);
    }
    auto C = ensure_player_character(w);

    for (auto k = 0u; k < n; k++)
    {
        const auto& r = routes[k];
        auto index = C->index();
        C->teleport_to(index, r.from.coord(), r.from.offset(), rotation_COUNT);
        center_camera_on(r.from);
        co_yield {};

        auto res = M->astar().Dijkstra<1>(w, r.from, r.to, r.max_dist, Vector2ui{mazes::bbox_size},
                                          Search::blocks_all_but(C->id));
        if (!res.is_found())
        {
            ERR << "driver: maze3" << mazes::name(kind(k)) << "has no path"
                << r.from << "->" << cat(r.to, ",") << "closest" << res.distance() << "px";
            fm_abort("%s", "maze3: unroutable");
        }
        co_await pan_along_path(res.path());
    }
}

task app::scene_maze_exit()
{
#ifdef FM_NO_DEBUG3
    constexpr u32 count = 54;
#else
    constexpr u32 count = 9;
#endif
    // The first four exit W, E, W, N, every side the first nine use. One walk covers walking.
    constexpr u32 short_count = 4, short_walks = 1;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto n = shorten ? short_count : count, walks = shorten ? short_walks : count;
    constexpr u64 seed0 = 1;
    // The walk animation advances a frame per pixel and holds two steps in 60 frames, so from 30 a
    // step shows in two poses or runs backwards. The scene tests the search, and a faster walk
    // fits more mazes.
    constexpr float speed = 50;
    // At this speed the critter moves every frame; standing still this long means the script
    // ended without reporting, as when maybe_stop_auto_movement() cuts it short.
    constexpr u32 stall_frames = 30;
    constexpr auto hold_dt = Second*3/2;
    const auto hold = pgo_driver_use_short_scenes() ? short_hold_dt : hold_dt;
    constexpr u8 size = 24;
    constexpr auto bbox = Vector2ui{size};
    auto& w = M->world();
    auto& pool = M->astar().pool_registry().pass_pool(Pass::Params{astar::default_div_size, size, pass_mode::pass});
    // reset_world() spawns the player inside the footprint, where it would block the search and the walk.
    auto P = ensure_player_character(w);
    auto P_index = P->index();
    P->teleport_to(P_index, point{chunk_coords_{-1, -1, 0}, local_coords{}, {}}, rotation_COUNT);

    auto gen = Random::splitmix64{};
    Random::seed(gen, seed0);
    for (auto i = 0u; i < n; i++)
    {
        const auto seed = Random::next(gen);
        const auto r = mazes::replace(w, {0, 0, 0}, mazes::exit_cells, seed, pool, _character_id);
        critter_proto p;
        p.name = "maze"_s;
        p.speed = speed;
        p.bbox_size = Vector2ub{size};
        p.offset = r.from.offset();
        fm_assert(w[r.from.chunk3()].can_place_object(p, r.from.local()));
        auto C = w.make_object<critter>(w.make_id(), r.from.coord(), move(p));
        center_camera_on(r.from);
        co_yield {};

        auto res = M->astar().Dijkstra<1>(w, r.from, r.to, r.max_dist, bbox, Search::blocks_all_but(C->id));
        // Same partial-route trap as scene_walk.
        if (!res.is_found())
        {
            ERR << "driver: maze-exit seed" << seed << "has no path"
                << r.from << "->" << cat(r.to, ",") << "closest" << res.distance() << "px";
            fm_abort("%s", "maze-exit: unroutable");
        }
        const auto len = res.cost();
        if (!M->astar().string_pull(w, res, bbox, Search::blocks_all_but(C->id)))
            fm_warn("maze-exit: seed %llu: string pull gave up", (unsigned long long)seed);
        if (i >= walks)
        {
            C->chunk().kill_object(*C, C->index());
            continue;
        }
        const auto frame0 = w.frame_no();
        C->script.do_reassign(critter_script::make_walk_script(move(res)), C);

        auto last = C->position();
        for (u32 still = 0; C->last_walk == critter::walk_result::none; )
        {
            co_yield {};
            const auto pos = C->position();
            center_camera_on(pos);
            if (pos != last)
            {
                last = pos;
                still = 0;
            }
            else if (++still == stall_frames)
                fm_abort("maze-exit: seed %llu: walker stopped", (unsigned long long)seed);
        }
        if (C->last_walk != critter::walk_result::arrived)
            fm_abort("maze-exit: seed %llu: walk ended with %d", (unsigned long long)seed, (int)C->last_walk);
        fm_assert_equal(r.to, C->position());
        fm_debug("maze-exit: seed %llu, route %u px over %u tiles, %llu frames",
                 (unsigned long long)seed, len, r.bfs_tiles, (unsigned long long)(w.frame_no() - frame0));

        const auto t0 = M->world().game_time();
        do
            co_yield {};
        while (M->world().game_time() - t0 < hold);
        C->chunk().kill_object(*C, C->index());
    }
}

task app::scene_maze4() { co_await scene_long_route(mazes::long_route_outside::braid, mazes::long_route_entrance::open); }
task app::scene_maze5() { co_await scene_long_route(mazes::long_route_outside::open, mazes::long_route_entrance::open); }
task app::scene_maze6() { co_await scene_long_route(mazes::long_route_outside::open, mazes::long_route_entrance::walled); }

task app::scene_long_route(mazes::long_route_outside outside, mazes::long_route_entrance entrance)
{
    constexpr u32 div = 8, short_max_dist = 5'120;
    constexpr auto hold_dt = Second*5/2;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto max_dist = shorten ? short_max_dist : Search::cache::max_dist_limit(div);
    const auto hold = shorten ? short_hold_dt : hold_dt;
    const bool walled = entrance == mazes::long_route_entrance::walled;
    const char* const name = walled ? "maze6" : outside == mazes::long_route_outside::braid ? "maze4" : "maze5";
    auto gen = Random::splitmix64{};
    Random::seed(gen, 1);
    const auto seed = Random::next(gen);
    auto& w = M->world();
    auto& objects = M->astar().pool_registry().object_pool(Pass::Params{div, mazes::bbox_size, pass_mode::pass});
    const auto t0 = Time::now();
    const auto r = mazes::build_long_route(w, outside, entrance, {0, 0, 0}, max_dist, seed, objects.pass_pool());
    const auto build_time = Time::to_seconds(Time::now() - t0);
    auto C = ensure_player_character(w);
    auto index = C->index();
    C->teleport_to(index, r.from.coord(), r.from.offset(), rotation_COUNT);
    center_camera_on(r.from);
    co_yield {};

    auto res = M->astar().Dijkstra<1>(w, objects, r.from, r.to, r.max_dist, Vector2ui{mazes::bbox_size},
                                      Search::blocks_all_but(C->id));
    if (walled)
    {
        if (res.is_found())
            fm_abort("%s: seed %llu has a path", name, (unsigned long long)seed);
        fm_debug("%s: seed %llu, max_dist %u, %u nodes, built in %.2f s, searched in %.2f s",
                 name, (unsigned long long)seed, r.max_dist, M->astar().last_node_count(),
                 (double)build_time, (double)res.time());
    }
    else
    {
        if (!res.is_found())
        {
            ERR << "driver:" << name << "seed" << seed << "has no path" << r.from << "->" << cat(r.to, ",")
                << "closest" << res.distance() << "px";
            fm_abort("%s: unroutable", name);
        }
        fm_debug("%s: seed %llu, route %u px over %u tiles, max_dist %u, %u nodes, built in %.2f s, searched in %.2f s",
                 name, (unsigned long long)seed, res.cost(), r.bfs_tiles, r.max_dist, M->astar().last_node_count(),
                 (double)build_time, (double)res.time());
        co_await pan_along_path(res.path());
        _driver->route = Array<point>{InPlaceInit, res.path()};
    }
    co_await hold_for(hold);
    _driver->route = {};
}

// The Maze test's build and solve teleport the player to the maze entrance. Unless the camera
// follows, the player looks deleted.
task app::scene_maze_test()
{
    auto& w = M->world();
    const auto win = Vector2(M->window_size());
    const auto check = [&](const char* step) {
        const auto px = point_to_pixel(ensure_player_character(w)->position());
        if (px.x() < 0 || px.y() < 0 || px.x() >= win.x() || px.y() >= win.y())
        {
            ERR << "driver: maze-test: player at pixel" << px << "after" << step
                << nospace(", window") << win;
            fm_abort("%s", "maze-test: player off-screen");
        }
    };
    tests::base_test::Value v;
    v.type = tests::base_test::ValueType::u32;

    do_key(key_mode_tests);
    tests().switch_to(floormat::tests::Test::maze);
    co_yield {};
    v.u32 = 0;
    tests().current_test->advance(*this, v);
    co_yield {};
    check("build");

    // Away from the entrance, so solve has to bring the camera back itself.
    center_camera_on(point{});
    co_yield {};
    v.u32 = 1;
    tests().current_test->advance(*this, v);
    co_yield {};
    check("solve");
    tests().switch_to(floormat::tests::Test::none);
}

// Nothing else in the driver runs the lightmap. do_lightmap_test() keys off tested_light_chunk
// alone and draws every frame it is set, so the scene names a chunk rather than walking the popup
// menu -- a fabricated click cannot reach an ImGui MenuItem.
//
// Cost per frame is two full-image passes per light in the block: a 1024^2 shadow mask over every
// occluder segment of all 16 chunks, then the light quad. num_tested is the frame dial; the
// segment count is generate_lightmap_scene()'s.
task app::scene_cover()
{
    // One rotation a second of update() time. With --fixed-framerate, a slow build takes longer
    // in real time but plays the same frames. 32 octants, so the whole thing is over half a
    // minute at speed -- octant_dt is the dial.
    constexpr auto octant_dt = Second/3, short_octant_dt = Second/20;
    const auto dt = pgo_driver_use_short_scenes() ? short_octant_dt : octant_dt;

    populate_scene_cover();
    auto& w = M->world();
    auto C = ensure_player_character(w);
    const auto center = C->position();
    center_camera_on(center);

    // cover_test draws the distance grid for the selected octant plus a ray per octant from the
    // clicked cell. Nothing in the driver reproduces that, so the scene drives the test.
    do_key(key_mode_tests);
    tests().switch_to(floormat::tests::Test::cover);
    set_cursor_at(center);
    // The test reads cursor_state().point() and quietly does nothing when it is empty.
    (void)cursor_point();
    // Mouse-up, not down: cover_test::handle_mouse_click returns early while is_down.
    set_mouse_button_state(mouse_button_left, true);
    set_mouse_button_state(mouse_button_left, false);
    co_yield {};

    // update_post() fills the selected octant before any other.
    u32 built = 0;
    for (auto k = 0u; k < Grid::Cover::octant_count; k++)
    {
        const auto t0 = M->world().game_time();
        do
            co_yield {};
        while (M->world().game_time() - t0 < dt);
        auto val = tests().current_test->advance(*this, {});
        fm_assert(val.type == tests::base_test::ValueType::u32);
        built |= val.u32;
    }
    // Every octant was selected once and each selection is ensured on the next frame, so a gap
    // here means filling an octant silently failed rather than that the scene ran short.
    fm_assert_equal((u32)-1, built);

    fm_debug("cover: %u octants at %u ms each, all built", Grid::Cover::octant_count,
             (u32)Time::to_milliseconds(dt));

    // tests_post_update() runs in every editor mode, so a cover_test left alive keeps calling
    // fill_next_unfilled_octant() every frame of the next scene.
    tests().switch_to(floormat::tests::Test::none);
    do_key(key_mode_none);
    co_yield {};
}

task app::scene_lightmap()
{
    // All nine testable chunks. Every frame rebuilds the occlusion mesh and runs all 48 lights of the block.
    constexpr u32 num_tested = 9, short_num_tested = 1, frames_per_light = 8, short_frames_per_light = 1;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto tested = shorten ? short_num_tested : num_tested;
    const auto light_frames = shorten ? short_frames_per_light : frames_per_light;

    populate_scene_lightmap();
    auto& w = M->world();
    co_yield {};

    for (auto n = 0u; n < tested; n++)
    {
        const auto pt = lightmap_light(n);
        center_camera_on(pt);
        tested_light_chunk = pt.chunk3();

        // No inspector windows: they open over the preview and hide the thing the scene exists to
        // show. draw_light_info()'s labels are overlay text and stay.

        // What the shadow pass is actually fed, counted with add_colliders()'s own predicate.
        // A lightmap that renders nothing looks exactly like one that renders fast.
        if (n == 0)
        {
            const auto ch = pt.chunk3();
            const auto ns = M->lightmap_shader().iter_bounds();
            u32 walls = 0, boxes = 0, lights = 0, chunks = 0;
            for (int j = ch.y - ns; j < ch.y + ns; j++)
                for (int i = ch.x - ns; i < ch.x + ns; i++)
                {
                    auto* cʹ = w.at(chunk_coords_{(i16)i, (i16)j, ch.z});
                    if (!cʹ)
                        continue;
                    chunks++;
                    constexpr auto lo = Vector2{-2*(float)chunk_size_xy}, hi = Vector2{3*(float)chunk_size_xy};
                    cʹ->rtree()->Search(lo.data(), hi.data(), [&](object_id data, const chunk::RTree::Rect&) {
                        const auto x = std::bit_cast<collision_data>(data);
                        if (!can_pass_through_mask(can_see_through_mask, (pass_mode)x.pass))
                            (x.type == (u64)collision_type::geometry ? walls : boxes)++;
                        return true;
                    });
                    for (const light& L : cʹ->objects().list<light>())
                        lights += L.max_distance >= 1e-6f;
                }
            fm_debug("lightmap: %u chunks, %u walls + %u boxes = %u segments, %u lights",
                     chunks, walls, boxes, (walls + boxes)*4, lights);
            fm_assert(chunks == 16 && lights >= chunks && walls > 0 && boxes > 0);
        }

        co_yield {light_frames};

        // A black preview and a working one cost the same wall time, so the accumulation texture
        // is read back rather than trusted. do_lightmap_test() runs from app::draw(), ahead of
        // app::update() and this coroutine, so the frames above have already filled it.
        if (n == 0)
        {
            auto img = M->lightmap_shader().accum_texture().image(0, {PixelFormat::RGBA8Unorm});
            const auto data = img.data();
            u32 dark = 0, sat = 0; u64 sum = 0;
            for (auto i = 0uz; i + 3 < data.size(); i += 4)
            {
                const u32 v = Math::max({(u32)(u8)data[i], (u32)(u8)data[i+1],
                                              (u32)(u8)data[i+2]});
                sum += v;
                dark += v < 70;
                sat += v >= 253;
            }
            const auto total = (u32)(data.size()/4), medium = total - dark - sat;
            const auto mean = (double)sum/total;
            const auto dark_pct = (double)dark*100/total, medium_pct = (double)medium*100/total,
                       sat_pct = (double)sat*100/total;
            fm_debug("lightmap: accum %ux%u, mean %.1f, dark %.1f%%, medium %.1f%%, saturated %.1f%%",
                     (unsigned)img.size().x(), (unsigned)img.size().y(),
                     mean, dark_pct, medium_pct, sat_pct);
            fm_assert(mean > 80 && mean < 125);
            fm_assert(dark_pct > 30 && dark_pct < 50);
            fm_assert(medium_pct > 45 && medium_pct < 65);
            fm_assert(sat_pct > 1 && sat_pct < 8);
        }
    }

    // Left set, the lightmap would keep rendering over whatever world the next scene builds.
    tested_light_chunk = {};

    fm_debug("lightmap: %u chunks tested, %u frames each", tested, light_frames);
}

// Measures frame time over the lightmap world with "Show lightmap" off, then on.
// The window size, from --geometry, sets the lightmap's size.
task app::scene_window_sized_lightmap()
{
    constexpr u32 num_camera_positions = 9, frames_per_position = 16, short_frames_per_position = 1;
    const auto frames = pgo_driver_use_short_scenes() ? short_frames_per_position : frames_per_position;

    fm_assert(!_render_lightmap);
    populate_scene_lightmap();
    // Keeps do_lightmap_test() from computing the 1024x1024 lightmap every frame.
    tested_light_chunk = {};

    // One frame per position first, so the timed frames find every chunk's mesh built.
    for (auto n = 0u; n < num_camera_positions; n++)
    {
        center_camera_on(lightmap_light(n));
        co_yield {};
    }

    double ms_per_frame[2];
    for (auto is_lightmap_on : { false, true })
    {
        if (is_lightmap_on)
            do_key(key_render_lightmap);
        GL::Renderer::finish();
        const auto t0 = Time::now();
        for (auto n = 0u; n < num_camera_positions; n++)
        {
            center_camera_on(lightmap_light(n));
            co_yield {frames};
        }
        GL::Renderer::finish();
        ms_per_frame[is_lightmap_on] = (double)Time::to_milliseconds(Time::now() - t0) / (num_camera_positions * frames);
    }

    const auto img = M->lightmap_shader().window_sized_accum_texture().image(0, {PixelFormat::RGBA8Unorm});
    const auto data = img.data();
    u64 sum = 0;
    for (auto i = 0uz; i + 3 < data.size(); i += 4)
        sum += Math::max({(u32)(u8)data[i], (u32)(u8)data[i+1], (u32)(u8)data[i+2]});
    const auto mean = (double)sum / (double)(data.size()/4);
    fm_debug("window-sized-lightmap: %dx%d lightmap, mean %.1f, hash %016llx, %u frames, off %.3f ms/frame, "
             "on %.3f ms/frame", img.size().x(), img.size().y(), mean,
             (unsigned long long)hash_buf(data.data(), data.size()), num_camera_positions * frames,
             ms_per_frame[0], ms_per_frame[1]);
    fm_assert(mean > 1);

    do_key(key_render_lightmap);
    fm_assert(!_render_lightmap);
}


task app::scene_grids()
{
    // build_impl's trip counts and branch weights vary with Params, so this builds a pool for each
    // Params in play: raycast_params, the player's walk pool's, and cover's 8/8 shoot_through.
    // Pins per occupancy sample, and samples per frame. The work is the sample count -- each is
    // 16 pins and three pool builds -- and steps_per_frame does not change it. Frames are not
    // work: 84% of a frame placing pins is draw_world() re-emitting every stool placed so far, which grows
    // with the pin count and has nothing to do with the grids. A pin marks the grids stale when
    // placed, so a second sample in the same frame still rebuilds for real.
    constexpr u32 pins_per_step = 16, steps_per_frame = 8, max_pins = 1u << 14;
    constexpr u32 short_steps_per_frame = 128;
    // Stop once the bitmap is this full. Past it a new pin only takes cells an earlier one had
    // already taken, while a build still walks every object in the chunk. Read off cover's grid.
    constexpr float fill_target = .9f;
    // These count the frames cover_test fills octants in, on the empty chunk and again on the filled one.
    // fill_octant() raycasts only cells near the grid's edge, and computes the others without a raycast.
    constexpr u32 cover_octant_budget = Grid::Cover::octant_count, short_cover_octant_budget = 2;
    const bool shorten = pgo_driver_use_short_scenes();
    const auto steps = shorten ? short_steps_per_frame : steps_per_frame;
    const auto octant_budget = is_valgrind() ? short_cover_octant_budget : cover_octant_budget;

    populate_scene_grids();
    auto& w = M->world();
    auto& c = w[chunk_coords_{0, 0, 0}];
    auto C = ensure_player_character(w);
    const auto center = C->position();
    center_camera_on(center);

    Pass::Pool pass_raycast{raycast_params};
    Pass::Pool pass_cover{Pass::Params{8, pass_mode::shoot_through}};
    Pass::Pool pass_critter{Pass::Params{astar::default_div_size, C->bbox_size.max(), pass_mode::pass}};

    const auto rebuild = [&](Pass::Pool& pool) { pool[c].build_if_stale(); };

    const auto fill_ratio = [](Pass::Grid g)
    {
        const auto n = g.div_count() * g.div_count();
        u32 blocked = 0;
        for (auto k = 0u; k < n; k++)
            blocked += !g.bit(k);
        return (float)blocked / (float)n;
    };

    // The grid and cover tests own the grids they draw, so driving them is both the only way to
    // see this scene work and the only route the two overlays get profiled at all. Each click makes
    // grid_test re-extract the chunk bitmap.
    do_key(key_mode_tests);
    set_cursor_at(center);
    // Both tests read cursor_state().point() and quietly do nothing when it is empty, so without
    // this the scene would run to completion having drawn neither overlay.
    (void)cursor_point();
    const auto step_test = [&]
    {
        // Unlike in scene_raycast, the cursor stays put on purpose. What changed between frames
        // is the world, not the cursor, and re-extracting is the whole point.
        set_mouse_button_state(mouse_button_left, true);
        set_mouse_button_state(mouse_button_left, false);
    };

    // Empty chunk first. With nothing to stop them the cover rays run their full chunk length,
    // which is the expensive end of fill_octant; after the pins go in they die immediately.
    tests().switch_to(floormat::tests::Test::cover);
    // After a click, cover_test fills the selected octant in the next frame. A click every frame only re-extracts.
    step_test();
    co_yield {};
    u32 built = 0;
    for (auto i = 0u; i < octant_budget; i++)
    {
        co_yield {};
        const auto val = tests().current_test->advance(*this, {});
        fm_assert(val.type == tests::base_test::ValueType::u32);
        built |= val.u32;
    }
    fm_assert(octant_budget <= (u32)std::popcount(built));

    tests().switch_to(floormat::tests::Test::grid);
    u32 num_pins = 0, num_builds = 0;
    float fill = 0;
    while (fill < fill_target && num_pins < max_pins)
    {
        for (auto s = 0u; s < steps && fill < fill_target && num_pins < max_pins; s++)
        {
            // Once per sample, not once per pin. Sixteen builds all describing near-identical
            // occupancy, each walking the whole chunk, is what made the tail crawl.
            for (auto k = 0u; k < pins_per_step; k++)
                add_grid_pin(num_pins++);
            rebuild(pass_raycast);
            rebuild(pass_cover);
            rebuild(pass_critter);
            num_builds += 3;
            fill = fill_ratio(pass_cover[c]);
        }
        step_test();
        co_yield {};
    }

    fm_assert(fill >= fill_target);

    // The pins are 8 px in a 1024-px chunk, so a bitmap that came back empty would mean the
    // objects never reached the RTree at all.
    fm_assert(!pass_raycast[c].is_all_empty());

    tests().switch_to(floormat::tests::Test::cover);
    step_test();
    co_yield {};
    built = 0;
    for (auto i = 0u; i < octant_budget; i++)
    {
        co_yield {};
        const auto val = tests().current_test->advance(*this, {});
        fm_assert(val.type == tests::base_test::ValueType::u32);
        built |= val.u32;
    }
    fm_assert(octant_budget <= (u32)std::popcount(built));

    fm_debug("grids: %u pins to %.0f%% full of %.0f%%, %u pass builds over 3 pools, "
             "%u cover octants of %u either side",
             num_pins, (double)fill*100, (double)fill_target*100, num_builds,
             octant_budget, Grid::Cover::octant_count);

    // tests_post_update() runs in every editor mode, so with key_mode_none alone cover_test goes on
    // filling octants, up to 886 raycasts a frame, and follows this scene into the next one's world.
    tests().switch_to(floormat::tests::Test::none);
    do_key(key_mode_none);

    // Steady state: nothing added, no pool marked stale, no test stepped. What a frame costs once
    // the world stops changing, which the loop placing pins cannot say -- each of its frames carries 16
    // object creations and three full pass builds.
    //
    // Bounded by update() time so the frame count is the same everywhere, and measured against
    // Time::now() because what a frame costs in real time is the question.
    constexpr auto idle_dt = Second*3;
    const auto idle = pgo_driver_use_short_scenes() ? short_hold_dt : idle_dt;
    const auto idle_t0 = M->world().game_time();
    const auto wall_t0 = Time::now();
    u32 idle_frames = 0;
    do
    {
        co_yield {};
        idle_frames++;
    } while (M->world().game_time() - idle_t0 < idle);

    const auto idle_ms = (double)Time::to_milliseconds(Time::now() - wall_t0);
    fm_debug("grids: idle %u frames in %.2f s over %u objects, %.2f ms/frame, %.1f fps",
             idle_frames, idle_ms/1000, num_pins, idle_ms/idle_frames,
             (double)idle_frames*1000/idle_ms);
}

void app::driver_draw_overlay()
{
    auto& D = *_driver;
    if (!D.running)
        return;

    ImDrawList& draw = *ImGui::GetForegroundDrawList();

    // Whole route, every frame of the pan. The camera reaches four windows of a route tens of
    // thousands of pixels long, so without the line there is nothing saying where the rest runs.
    if (!D.route.isEmpty())
    {
        constexpr auto route_color = 0x00ff40ff_imcol, goal_color = 0x0000ffff_imcol;
        const auto n = (u32)D.route.size();
        auto prev = point_to_pixel(D.route.front());
        draw.AddCircle(ImVec2(prev), 9, route_color, 0, 3);
        for (auto i = 1u; i < n; i++)
        {
            const auto p = point_to_pixel(D.route[i]);
            draw.AddLine(ImVec2(prev), ImVec2(p), route_color, 3);
            prev = p;
        }
        // The goal is where the pan is headed and is off-screen for most of it.
        constexpr float arm = 11;
        draw.AddLine({prev.x()-arm, prev.y()-arm}, {prev.x()+arm, prev.y()+arm}, goal_color, 3);
        draw.AddLine({prev.x()-arm, prev.y()+arm}, {prev.x()+arm, prev.y()-arm}, goal_color, 3);

    }

    if (D.num_rays == 0)
        return;

    // Cells first, rays over them: 32 rays' worth of sampled cells is a lot of box to read a
    // line against.
    for (auto i = 0u; i < D.num_rays; i++)
        draw_raycast_diag(*this, D.diags[i]);
    // 32 endpoint dots at raycast_test's size bury the pin field they are drawn over.
    constexpr float dot_size = .75f;
    for (const auto& ray : arrayView(D.rays.data(), D.num_rays))
        draw_raycast_line(*this, ray, dot_size);
}


void app::driver_start()
{
    M->set_events_ignored(true);
    _driver->running = true;
    _driver->scene_index = 0;
    _driver->pass_index = 0;
    _driver->frames_run = 0;
}

void app::driver_tick()
{
    auto& D = *_driver;
    if (!D.running)
        return;

    const auto& Scenes = scenes();

    if (D.frames_run == 0)
    {
        // driver_start() runs from app's ctor, before main_impl::exec() sizes anything, so the
        // window can only be pinned here.
        M->resize_window(M->settings().resolution);
        const auto size = M->window_size();
        D.base_window_size = size;
        std::printf("driver: %dx%d framebuffer, events ignored\n", size.x(), size.y());
        std::fflush(stdout);

        // An empty list is --scenes=none, which runs nothing and measures the driver's own
        // per-frame overhead.
        D.scene_mask = 0;
        for (auto name : StringView{M->settings().driver_scenes}.splitWithoutEmptyParts(','))
        {
            name = name.trimmed();
            u32 i = 0;
            while (i < Scenes.size() && StringView{Scenes[i].name} != name)
                i++;
            fm_assert(i < Scenes.size()); // name not found
            D.scene_mask |= u64{1} << i;
        }
    }

    D.frames_run++;

    bool just_started = false;
    if (D.scene_task.done())
    {
        if (D.scene_index > 0)
        {
            const StringView name = Scenes[D.scene_index-1].name;
            // Held input across a co_yield is normal -- that is how dragging works. Held input
            // across a scene boundary is a bug.
            if (D.held_buttons != mouse_button_none || D.mods != 0 || keys_->any() ||
                _editor->is_dragging())
                fm_abort("driver: scene '%s' leaked held input", name.data());
            release_all_input();
            std::printf("%-24s%12.3f ms %7u frames  pass %u\n", name.data(),
                        (double)Time::to_milliseconds(D.scene_started.update()),
                        D.frames_run - D.scene_first_frame, D.pass_index + 1);
            std::fflush(stdout);
            M->world().check_objects_in_sync();
            if (M->settings().driver_save_world)
                driver_save_world(D.scene_index, name, true);
            // A leaked window size would silently change every later scene's fill rate, and the
            // line above would not say so. Restored after the print, so neither scene's timing
            // carries the framebuffer rebuild. Repaired rather than asserted because a user
            // resizing the window is not the driver getting something wrong.
            if (M->window_size() != D.base_window_size)
            {
                fm_warn("driver: window resized to %dx%d, restoring",
                        M->window_size().x(), M->window_size().y());
                set_window_size(M->settings().resolution);
            }
        }
        for (;;)
        {
            while (D.scene_index < Scenes.size() && !(D.scene_mask & u64{1} << D.scene_index))
                D.scene_index++;
            if (D.scene_index < Scenes.size())
                break;
            if (++D.pass_index >= M->settings().driver_repeat)
            {
                D.running = false;
                return M->quit(0);
            }
            D.scene_index = 0;
        }
        DBG << ">>> scene:" << StringView{Scenes[D.scene_index].name};
        reset_world();
        maybe_initialize_chunk_({}, M->world()[{}]);
        D.scene_task = (this->*Scenes[D.scene_index].fn)();
        D.scene_index++;
        D.scene_started = Time::now();
        D.scene_first_frame = D.frames_run;
        just_started = true;
    }

    D.scene_task.tick();
    // populate_scene_*() runs inside the coroutine, on this first tick -- saving any earlier
    // would serialize an empty world instead of this scene's content.
    if (just_started && M->settings().driver_save_world)
        driver_save_world(D.scene_index, Scenes[D.scene_index-1].name, false);
}

} // namespace floormat

#endif // FLOORMAT_NO_PGO_DRIVER
