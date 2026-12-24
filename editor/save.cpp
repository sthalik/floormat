#include "app.hpp"
#include "imgui-raii.hpp"
#include "floormat/main.hpp"
#include "floormat/settings.hpp"
#include "src/world.hpp"
#include "loader/loader.hpp"
#include "serialize/savegame.hpp"
#include "compat/debug.hpp"
#include "compat/format.inl"
#include "compat/path.hpp"
#include "compat/sysexits.hpp"
#include <cstdio>
#include <ctime>
#include <cr/String.h>
#include <cr/Array.h>
#include <cr/Optional.h>

namespace floormat {

using namespace floormat::imgui;

namespace {

constexpr auto stock_save_dir = "save"_s, driver_save_dir = "driver-saves"_s;

// Returns an empty string when `user_data_dir` is empty.
String user_save_directory(StringView user_data_dir)
{
    // Path::join would return "save", the stock saves' directory.
    return user_data_dir ? Path::join(user_data_dir, "save"_s) : String{};
}

String quicksave_path(StringView dir, u16 version, StringView extension)
{
    char name[32];
    const auto len = snformat(name, "quicksave-{}{}", version, extension);
    fm_assert(len < sizeof name);
    return Path::join(dir, StringView{name, len});
}

bool ensure_directory(StringView dir)
{
    if (!dir.isEmpty() && Path::make(dir))
        return true;
    else
    {
        fm_warn("failed to create directory '%s'", dir.data());
        return false;
    }
}

} // namespace

void app::do_quicksave()
{
    const auto dir = user_save_directory(M->settings().user_data_dir);
    if (!ensure_directory(dir))
        return;
    const auto file = quicksave_path(dir, Serialize::proto_version, ".dat"_s),
               tmp = quicksave_path(dir, Serialize::proto_version, ".tmp"_s);
    auto& world = M->world();
    world.collect(true);
    if (Path::exists(tmp))
        Path::remove(tmp);
    std::fputs("quicksave... ", stderr); std::fflush(stderr);
    world.serialize(tmp);
    Path::move(tmp, file);
    std::fputs("done\n", stderr); std::fflush(stderr);
}

void app::do_quickload()
{
    const auto dir = user_save_directory(M->settings().user_data_dir);
    for (auto version = Serialize::proto_version; version >= Serialize::proto_version_min; version--)
        if (const auto file = quicksave_path(dir, version, ".dat"_s); Path::exists(file))
            return load_world_file(file);
    fm_warn("no quicksave");
}

void app::load_world_file(StringView path)
{
    // Re-checked: --load-game resolves the path in parse_cmdline, long before this call.
    if (!Path::exists(path) || Path::isDirectory(path))
    {
        WARN << "no such file" << quoted(path);
        return;
    }
    std::fputs("load '", stderr);
    std::fwrite(path.data(), path.size(), 1, stderr);
    std::fputs("'... ", stderr);
    std::fflush(stderr);
    reset_world(world::deserialize(path, loader_policy::warn));
    std::fputs("done\n", stderr); std::fflush(stderr);
}

String app::resolve_load_game_path(StringView name, StringView user_data_dir)
{
    const auto user_save_dir = user_save_directory(user_data_dir);
    for (const auto dir : { StringView{user_save_dir}, stock_save_dir, loader.startup_directory() })
    {
        // Path::join returns an absolute `name` unchanged.
        auto path = Path::join(dir, name);
        if (Path::exists(path) && !Path::isDirectory(path))
            return path;
    }
    ERR << "--load-game: no such file" << quoted(name);
    std::exit(EX_USAGE);
}

void app::driver_save_world(u32 scene_number, StringView scene_name, bool is_post)
{
    if (!ensure_directory(driver_save_dir))
        return;
    char path[96];
    // A StringView of a char[N] buffer spans all N bytes, not up to the NUL.
    const auto len = snformat(path, "{}/driver-{:02}_{}-{}.dat", driver_save_dir,
                              scene_number, scene_name, is_post ? "post"_s : "pre"_s);
    fm_assert(len < sizeof path);
    auto& w = M->world();
    w.collect(true);
    w.serialize(StringView{path, len, StringViewFlag::NullTerminated});
}

void app::do_load_file()
{
    _show_load_pane = !_show_load_pane;
}

void app::draw_load_pane(float main_menu_height)
{
    if (!_show_load_pane)
        return;

    const auto dpi = M->dpi_scale();
    ImGui::SetNextWindowPos({60*dpi.x(), (main_menu_height + 1) * dpi.y()}, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize({460*dpi.x(), 420*dpi.y()}, ImGuiCond_Appearing);

    bool is_open = true;
    if (auto _ = begin_window("Load save file"_s, &is_open))
    {
        using LF = Path::ListFlag;
        const auto user_save_dir = user_save_directory(M->settings().user_data_dir);
        for (const auto dir : { StringView{user_save_dir}, stock_save_dir, driver_save_dir })
        {
            const auto _ = push_id(dir);
            if (!Path::exists(dir))
                continue;
            auto files = Path::list(dir, LF::SkipDirectories|LF::SkipSpecial|LF::SkipDotAndDotDot|
                                         LF::SortAscending);
            ImGui::SeparatorText(dir.data());
            if (!files)
                continue;
            for (const StringView file : *files)
            {
                if (!file.hasSuffix(".dat"_s))
                    continue;
                auto path = Path::join(dir, file);
                char date[24] = "";
                if (const auto ns = Path::lastModification(path))
                {
                    const auto t = std::time_t(*ns / 1000000000);
                    if (const auto* tm = std::localtime(&t))
                        std::strftime(date, sizeof date, "%Y-%m-%d %H:%M", tm);
                }
                char label[256];
                snformat(label, "{}", file);
                const bool clicked = ImGui::Selectable(label);
                ImGui::SameLine(300*dpi.x());
                ImGui::TextUnformatted(date);
                if (clicked)
                {
                    _show_load_pane = false;
                    load_world_file(path);
                    return;
                }
            }
        }
    }

    if (!is_open)
        _show_load_pane = false;
}

void app::do_new_file()
{
    reset_world();
    auto& w = M->world();
    maybe_initialize_chunk_({}, w[{}]);
}

} // namespace floormat
