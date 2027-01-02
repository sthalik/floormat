#include "app.hpp"
#include "editor.hpp"
#include "pgo-scenes.hpp"
#include "compat/any-of.hpp"
#include "compat/assert.hpp"
#include "compat/contains.hpp"
#include "compat/debug.hpp"
#include "compat/game-mode.hpp"
#include "compat/sysexits.hpp"
#include "compat/split-string.hpp"
#include "compat/path.hpp"
#include "src/anim-atlas.hpp"
#include "src/critter.hpp"
#include "src/sprite-atlas.hpp"
#include "src/world.hpp"
#include "floormat/main.hpp"
#include "floormat/settings.hpp"
#include "loader/loader.hpp"
#include "shaders/lightmap.hpp"
#include <cr/StringIterable.h>
#include <cr/Arguments.h>
#include <cr/GrowableArray.h>

namespace floormat {

namespace {

constexpr const char* const true_values[]  = { "1", "true", "yes", "y", "Y", "on", "ON", "enable", "enabled", };
constexpr const char* const false_values[] = { "0", "false", "no", "n", "N", "off", "OFF", "disable", "disabled", };

bool parse_bool(StringView name, const Corrade::Utility::Arguments& args)
{
    auto str = args.value<StringView>(name);
    if (contains(true_values, str))
        return true;
    else if (contains(false_values, str))
        return false;
    ERR << cat("invalid --", name) << "argument" << quoted(str) << nospace(": should be 'true' or 'false'");
    std::exit(EX_USAGE);
}

u32 parse_uint(StringView name, const Corrade::Utility::Arguments& args)
{
    auto str = args.value<StringView>(name);
    u32 value = 0;
    int n = 0;
    // %u accepts a leading '-' and wraps, so a digit must come first
    if (str.isEmpty() || str[0] < '0' || str[0] > '9' ||
        std::sscanf(str.data(), "%u%n", &value, &n) != 1 || (usize)n != str.size())
    {
        ERR << cat("invalid --", name) << "argument" << quoted(str) << nospace(": should be a number");
        std::exit(EX_USAGE);
    }
    return value;
}

float parse_float(StringView name, const Corrade::Utility::Arguments& args, float min, float max)
{
    auto str = args.value<StringView>(name);
    float value = 0;
    int n = 0;
    if (std::sscanf(str.data(), "%f%n", &value, &n) != 1 || (usize)n != str.size() || !(value >= min && value <= max))
    {
        ERR << cat("invalid --", name) << "argument" << quoted(str)
            << nospace(": should be a number from") << min << "to" << max;
        std::exit(EX_USAGE);
    }
    return value;
}

} // namespace

Optional<struct point> cursor_state::point() const
{
    if (tile)
        return {InPlaceInit, *tile, *subpixel};
    else
        return {};
}

floormat_main& app::main() { return *M; }
const cursor_state& app::cursor_state() { return cursor; }

bptr<critter> app::ensure_player_character(world& w)
{
    return w.ensure_player_character(_character_id);
}

void app::reset_world()
{
    if (M)
        reset_world(world{});
}

void app::reset_world_pre()
{
    auto& w = M->world();
    w.finish_scripts();
    _editor->on_release();
    //_editor->clear_selection();
    kill_popups(true);
    tested_light_chunk = {};
    tests_reset_mode();
    clear_keys();
    _character_id = 0;
    _render_vobjs = true;
    M->set_render_vobjs(_render_vobjs);
    _render_all_z_levels = true;
    _update_all_chunks = false;
    _timestamp = 0;
    const auto pixel = cursor.pixel;
    cursor = {};
    cursor.pixel = pixel;
}

void app::reset_world_post()
{
    auto& w = M->world();
    w.set_check_objects_each_frame(!M->settings().driver);
    w.collect(true);
    ensure_player_character(w);
    update_cursor_tile(cursor.pixel);
    w.init_scripts();
    M->reset_fps();
}

void app::reset_world(class world&& wʹ)
{
    fm_assert(M);
    reset_world_pre();
    M->reset_world(move(wʹ));
    reset_world_post();
}

int app::exec()
{
    return M->exec();
}

fm_settings app::parse_cmdline(int argc, const char* const* const argv)
{
    fm_settings opts;
#ifdef FLOORMAT_NO_PGO_DRIVER
    // Not registered below, so Corrade would reject them as unknown without saying why.
    for (int i = 1; i < argc; i++)
        if (StringView{argv[i]}.hasPrefix("--driver"_s) || StringView{argv[i]}.hasPrefix("--scenes"_s))
        {
            ERR << argv[i] << "needs a build without FLOORMAT_NO_PGO_DRIVER";
            std::exit(EX_USAGE);
        }
#endif
    Corrade::Utility::Arguments args{};
    args.addSkippedPrefix("magnum")
        .addOption("vsync", "1").setFromEnvironment("vsync", "FLOORMAT_VSYNC").setHelp("vsync", "vertical sync", "true|false")
        .addOption('g', "geometry", "").setHelp("geometry", "width x height, e.g. 1024x768", "WxH")
        .addOption("gamma", "").setHelp("gamma", "the display's gamma; 2.2 draws unlit art unchanged, higher is brighter", "GAMMA")
        .addOption("lightmap-scale", "1").setHelp("lightmap-scale", "the lightmap's texels per window pixel on each axis; 0.5 is faster, 2 draws shadow edges more finely", "SCALE")
        .addOption("window", "windowed").setFromEnvironment("window", "FLOORMAT_WINDOW_MODE").setHelp("window", "window mode", "fullscreen|maximized|windowed|minimized")
        .addOption("fixed-framerate", "").setHelp("fixed-framerate", "feed update() a constant dt, 0 for the measured frame time; 60 with --scenes, else 0", "HZ")
        .addOption("load-game", "").setHelp("load-game", "load a savegame at startup; a relative FILE is looked up in save/ under --home-dir, then among the stock saves, then in the directory the editor started in", "FILE")
        .addOption("home-dir", "").setHelp("home-dir", "use DIR instead of ~/.floormat, which keeps quicksaves in save/; a relative DIR is relative to the directory the editor started in", "DIR")
        .addOption("log-frame-times", "").setHelp("log-frame-times", "append each drawEvent()'s duration in ns, one per line, to FILE or, for -, to stdout; a relative FILE is relative to the directory the editor started in", "FILE")
        .addBooleanOption("show-fps").setHelp("show-fps", "print FPS to stderr every 5 seconds")
        .addOption("atlas-layer-copy", "sparse-texture").setHelp("atlas-layer-copy", "how the sprite atlas texture grows: blit keeps the old and the new texture in VRAM at once, readback copies the old one's layers through system memory, pixel-buffer-readback copies them through GL pixel buffer objects, sparse-texture commits new layers in place where ARB_sparse_texture allows and blits otherwise", "blit|readback|pixel-buffer-readback|sparse-texture")
#ifndef FLOORMAT_NO_PGO_DRIVER
        .addOption("scenes", "off").setHelp("scenes", "run driver scenes, then quit; names or list|all|coverage|profile|none", "a,b,c")
        .addOption("driver-repeat", "1").setHelp("driver-repeat", "run the scene table N times", "N")
        .addBooleanOption("driver-no-swapbuffers").setHelp("driver-no-swapbuffers", "skip swapBuffers(), leaving the window blue")
        .addBooleanOption("driver-save-world").setHelp("driver-save-world", "write share/floormat/driver-saves/driver-NN_<scene>-{pre,post}.dat around every scene")
#endif
        .parse(argc, argv);
    if (const auto s = args.value<StringView>("home-dir"))
        opts.home_dir = Path::join(loader.startup_directory(), s);
    else if (const auto home = Path::homeDirectory())
        opts.home_dir = Path::join(*home, ".floormat"_s);
    if (const auto s = args.value<StringView>("load-game"))
        opts.load_game = resolve_load_game_path(s, opts.home_dir);
    if (const auto s = args.value<StringView>("log-frame-times"); s && s != "-"_s)
        opts.log_frame_times = Path::join(loader.startup_directory(), s);
    else
        opts.log_frame_times = String{s};
    opts.show_fps = args.isSet("show-fps");
    opts.vsync = parse_bool("vsync", args);
    if (const auto str = args.value<StringView>("atlas-layer-copy"); str == "blit"_s)
        opts.atlas_layer_copy = SpriteAtlas::layer_copy_mode::blit;
    else if (str == "readback"_s)
        opts.atlas_layer_copy = SpriteAtlas::layer_copy_mode::readback;
    else if (str == "pixel-buffer-readback"_s)
        opts.atlas_layer_copy = SpriteAtlas::layer_copy_mode::pixel_buffer_readback;
    else if (str == "sparse-texture"_s)
        opts.atlas_layer_copy = SpriteAtlas::layer_copy_mode::sparse_texture;
    else
    {
        ERR << "invalid --atlas-layer-copy argument" << quoted(str);
        std::exit(EX_USAGE);
    }
#ifndef FLOORMAT_NO_PGO_DRIVER
    if (const auto arg = args.value<StringView>("scenes"); arg != "off"_s)
    {
        // split_string() yields nothing for it, which would pass as --scenes=none.
        if (arg.isEmpty())
        {
            ERR << "invalid --scenes argument ''";
            std::exit(EX_USAGE);
        }
        const auto scenes = app::scenes();
        const auto driver_scenes = split_string(arg, ',');
        Array<StringView> output; arrayReserve(output, 16);
        const auto pushnew = [&](StringView s) {
            if (!contains(output, s))
                arrayAppend(output, s);
        };
        for (StringView name : driver_scenes)
        {
            if (name == "help"_s || name == "list"_s)
            {
                for (const auto& s : scenes)
                    std::printf("%-24s%s\n", s.name.str,
                                s.mode == driver_mode::coverage ? "coverage" : "profile");
                std::fflush(stdout);
                std::exit(0);
            }
            else if (name == "none"_s)
                arrayClear(output);
            else if (name == "all"_s)
            {
                for (const auto& s : scenes)
                    pushnew(s.name);
            }
            else if (name == "coverage"_s || name == "profile"_s)
            {
                const auto mode = name == "coverage"_s ? driver_mode::coverage : driver_mode::profile;
                for (const auto& s : scenes)
                    if (s.mode == mode)
                        pushnew(s.name);
            }
            else
            {
                if (any_of(scenes, [&](const auto& s) { return StringView{s.name} == name; }))
                    pushnew(name);
                else
                {
                    // Scoped because Error's dtor writes the newline and std::exit() skips dtors.
                    {
                        auto err = ERR;
                        err << "invalid --scenes name" << quoted(name) << nospace(", known scenes:");
                        for (const auto& s : scenes)
                            err << StringView{s.name};
                    }
                    std::exit(EX_USAGE);
                }
            }
        }
        opts.driver_scenes = ","_s.join(output);
        opts.driver = true;
    }
    opts.driver_no_swapbuffers = args.isSet("driver-no-swapbuffers");
    if (opts.driver_no_swapbuffers && !opts.driver)
    {
        ERR << "--driver-no-swapbuffers needs --scenes";
        std::exit(EX_USAGE);
    }
    opts.driver_save_world = args.isSet("driver-save-world");
    if (opts.driver_save_world && !opts.driver)
    {
        ERR << "--driver-save-world needs --scenes";
        std::exit(EX_USAGE);
    }
    opts.driver_repeat = parse_uint("driver-repeat", args);
    if (opts.driver_repeat == 0)
    {
        ERR << "--driver-repeat must be at least 1";
        std::exit(EX_USAGE);
    }
    // An explicit 1 reads the same as the default.
    if (opts.driver_repeat != 1 && !opts.driver)
    {
        ERR << "--driver-repeat needs --scenes";
        std::exit(EX_USAGE);
    }
#endif
    // Scenes advance by dt, so with a measured one no two driver runs play the same frames.
    if (args.value<StringView>("fixed-framerate"))
        opts.fixed_framerate = parse_uint("fixed-framerate", args);
    else
        opts.fixed_framerate = opts.driver ? 60 : 0;
    // main_impl::do_update() clamps dt to 100 ms after substituting the fixed step, so
    // anything slower than 10 Hz would quietly run at 10.
    if (opts.fixed_framerate && opts.fixed_framerate < 10)
    {
        ERR << "--fixed-framerate must be at least 10";
        std::exit(EX_USAGE);
    }
    if (args.value<StringView>("gamma"))
        opts.gamma = parse_float("gamma", args, .1f, 10);
    opts.lightmap_scale = parse_float("lightmap-scale", args, lightmap_shader::min_texels_per_pixel,
                                      lightmap_shader::max_texels_per_pixel);
    if (auto str = args.value<StringView>("geometry"))
    {
        Vector2us size;
        int n = 0, ret = std::sscanf(str.data(), "%hux%hu%n", &size.x(), &size.y(), &n);
        if (ret != 2 || (usize)n != str.size() || Vector2ui(size).product() == 0)
        {
            ERR << "invalid --geometry argument" << quoted(str);
            std::exit(EX_USAGE);
        }
        else
            opts.resolution = Vector2i(size);
    }
    if (auto str = args.value<StringView>("window");
        str == "fullscreen")
    {
        opts.fullscreen_desktop = true;
        opts.resizable = false;
    }
    else if (str == "maximized")
        opts.maximized = true;
    else if (str == "windowed")
        (void)0;
    else if (str == "minimized")
        opts.minimized = true;
    else
    {
        ERR << "invalid window mode" << quoted(str);
        std::exit(EX_USAGE);
    }
    return opts;
}

int app::run_from_argv(const int argc, const char* const* const argv)
{
    auto opts = parse_cmdline(argc, argv);
    int ret;
    //auto [argv2, argc2] = make_argv_for_magnum(opts, argv ? argv[0] : "floormat");
    opts.argv = argv;
    opts.argc = argc;

    struct app* A = new app{move(opts)};
    floormat_main* M = A->M;
    fm_assert(M != nullptr);
    ret = A->exec();
    loader.destroy();
    delete A;
    delete M;
    return ret;
}

} // namespace floormat

int main(int argc, char** argv)
{
    floormat::loader_::maybe_init_system();
    const floormat::with_game_mode _;
    return floormat::app::run_from_argv(argc, argv);
}

#ifdef _MSC_VER
#include <cstdlib> // for __arg{c,v}
#ifdef __clang__
#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wmain"
#endif
extern "C" int __stdcall WinMain(void*, void*, void*, int);

extern "C" int __stdcall WinMain(void*, void*, void*, int)
{
    return main(__argc, __argv);
}
#ifdef __clang__
#    pragma clang diagnostic pop
#endif
#endif
