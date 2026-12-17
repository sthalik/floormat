#include "steam/steam.hpp"
#include <charconv>
#include <cstdio>
#include <cstring>
#include <cr/Array.h>
#include <windows.h>

using namespace floormat;

namespace {

constexpr char usage[] = R"(usage: floormat-steam-cli <app-id> <command> [args]
  info                      app id, persona name, Steam ID, language, cloud state
  owns <app-id>             whether the user owns an app
  dlc <app-id>              whether a DLC is installed
  progress <name> <n> <max> show progress toward an achievement
  global <name>             percentage of players who unlocked an achievement
  presence <key> <value>    set rich presence until the process exits
  achievements              every achievement with its unlock state
  unlock <name>             unlock an achievement
  clear <name>              lock an achievement again
  stat <name>               read a stat as int32 and as float
  cloud-ls                  list cloud files with their sizes
  cloud-get <name> [file]   copy a cloud file to file, or to stdout
  cloud-put <name> <file>   copy file into the cloud
  cloud-rm <name>           delete a cloud file
  self-test                 unlock and clear the first achievement, then
                            write, read back and delete probe.txt
Steam must be running and logged in.
)";

// After the first init() of a Steam session, steamclient fetches the stats asynchronously.
bool wait_for_stats() noexcept
{
    for (int i = 0; i < 40; i++)
    {
        auto name = Steam::achievement_name(0);
        if (!name.isEmpty() && Steam::is_achievement_unlocked(name))
            return true;
        Steam::run_callbacks();
        Sleep(50);
    }
    return false;
}

// Runs callbacks until status() leaves pending, for up to 5 s.
Steam::request_status wait_for_request(Steam::request_status (*status)() noexcept) noexcept
{
    for (int i = 0; i < 100 && status() == Steam::request_status::pending; i++)
    {
        Sleep(50);
        Steam::run_callbacks();
    }
    return status();
}

bool store_stats_and_wait() noexcept
{
    return Steam::store_stats() && wait_for_request(Steam::stats_store_status) == Steam::request_status::succeeded;
}

int print_global_achievement_percent(StringView name) noexcept
{
    if (!Steam::request_global_achievement_percentages() ||
        wait_for_request(Steam::global_achievement_percentages_status) != Steam::request_status::succeeded)
    {
        std::fprintf(stderr, "can't get global achievement percentages\n");
        return 1;
    }
    else if (auto percent = Steam::global_achievement_percent(name))
    {
        std::printf("%g\n", (double)*percent);
        return 0;
    }
    else
    {
        std::fprintf(stderr, "no achievement '%s'\n", name.data());
        return 1;
    }
}

int list_achievements() noexcept
{
    if (!wait_for_stats())
        std::fprintf(stderr, "warning: stats not received after 2 s\n");
    u32 n = Steam::num_achievements();
    for (u32 i = 0; i < n; i++)
    {
        auto name = Steam::achievement_name(i);
        auto unlocked = Steam::is_achievement_unlocked(name);
        std::printf("%s %s\n", !unlocked ? "error   " : *unlocked ? "unlocked" : "locked  ", name.data());
    }
    return 0;
}

int unlock_or_clear_achievement(StringView name, bool unlock) noexcept
{
    wait_for_stats();
    bool ok = unlock ? Steam::set_achievement(name) : Steam::clear_achievement(name);
    if (!ok)
    {
        std::fprintf(stderr, "no achievement '%s'\n", name.data());
        return 1;
    }
    else if (!store_stats_and_wait())
    {
        std::fprintf(stderr, "can't store stats\n");
        return 1;
    }
    else
        return 0;
}

int print_stat(StringView name) noexcept
{
    wait_for_stats();
    auto i = Steam::int_stat(name);
    auto f = Steam::float_stat(name);
    if (!i && !f)
    {
        std::fprintf(stderr, "no stat '%s'\n", name.data());
        return 1;
    }
    if (i)
        std::printf("int32 %d\n", *i);
    if (f)
        std::printf("float %g\n", (double)*f);
    return 0;
}

int list_cloud_files() noexcept
{
    u32 n = Steam::cloud_file_count();
    for (u32 i = 0; i < n; i++)
    {
        auto name = Steam::cloud_file_name(i);
        std::printf("%10d %s\n", Steam::cloud_file_size(name), name.data());
    }
    return 0;
}

int copy_cloud_file_out(StringView name, const char* path) noexcept
{
    if (!Steam::has_cloud_file(name))
    {
        std::fprintf(stderr, "no cloud file '%s'\n", name.data());
        return 1;
    }
    i32 size = Steam::cloud_file_size(name);
    Array<char> buf{NoInit, (usize)size};
    i32 read = Steam::read_cloud_file(name, ArrayView<void>{buf.data(), buf.size()});
    if (read != size)
    {
        std::fprintf(stderr, "read %d of %d bytes\n", read, size);
        return 1;
    }
    FILE* f = path ? std::fopen(path, "wb") : stdout;
    if (!f)
    {
        std::fprintf(stderr, "can't open '%s'\n", path);
        return 1;
    }
    bool ok = std::fwrite(buf.data(), 1, buf.size(), f) == buf.size();
    if (path)
        ok &= !std::fclose(f);
    return ok ? 0 : 1;
}

int copy_file_to_cloud(StringView name, const char* path) noexcept
{
    FILE* f = std::fopen(path, "rb");
    if (!f)
    {
        std::fprintf(stderr, "can't open '%s'\n", path);
        return 1;
    }
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    Array<char> buf{NoInit, (usize)size};
    bool ok = std::fread(buf.data(), 1, buf.size(), f) == buf.size();
    std::fclose(f);
    if (!ok || !Steam::write_cloud_file(name, ArrayView<const void>{buf.data(), buf.size()}))
    {
        std::fprintf(stderr, "can't write cloud file '%s'\n", name.data());
        return 1;
    }
    else
        return 0;
}

int delete_cloud_file(StringView name) noexcept
{
    if (!Steam::delete_cloud_file(name))
    {
        std::fprintf(stderr, "can't delete cloud file '%s'\n", name.data());
        return 1;
    }
    else
        return 0;
}

int run_self_test() noexcept
{
    bool ok = wait_for_stats();
    std::printf("stats received: %d\n", ok);
    auto name = Steam::achievement_name(0);
    if (ok && !name.isEmpty())
    {
        auto before = Steam::is_achievement_unlocked(name);
        bool unlocked = Steam::set_achievement(name) && store_stats_and_wait();
        auto during = Steam::is_achievement_unlocked(name);
        bool cleared = Steam::clear_achievement(name) && store_stats_and_wait();
        auto after = Steam::is_achievement_unlocked(name);
        bool pass = before && during && *during && unlocked && cleared && after && !*after;
        std::printf("%s: unlock and clear %s\n", name.data(), pass ? "ok" : "FAILED");
        ok &= pass;
    }
    constexpr auto file = "probe.txt"_s;
    constexpr char text[] = "floormat steam self-test";
    char buf[sizeof text] = {};
    bool written = Steam::write_cloud_file(file, ArrayView<const void>{text, sizeof text});
    i32 size = Steam::cloud_file_size(file);
    i32 read = Steam::read_cloud_file(file, ArrayView<void>{buf, sizeof buf});
    bool deleted = Steam::delete_cloud_file(file);
    bool pass = written && size == (i32)sizeof text && read == size && !std::memcmp(buf, text, sizeof text) &&
                deleted && !Steam::has_cloud_file(file);
    std::printf("%s: write, read back and delete %s\n", file.data(), pass ? "ok" : "FAILED");
    ok &= pass;
    return ok ? 0 : 1;
}

bool parse_u32(const char* str, u32& value) noexcept
{
    auto [end, ec] = std::from_chars(str, str + std::strlen(str), value);
    return ec == std::errc{} && !*end;
}

int run_command(StringView cmd, int argc, char** argv) noexcept
{
    u32 a = 0, b = 0;
    if (cmd == "info"_s)
    {
        std::printf("app id %u\npersona %s\nsteam id %llu\nlanguage %s\ncloud enabled %d\ntimeline %d\n",
                    Steam::app_id(), Steam::persona_name().data(), (unsigned long long)Steam::steam_id(),
                    Steam::current_game_language().data(), Steam::is_cloud_enabled(), Steam::has_timeline());
        return 0;
    }
    else if ((cmd == "owns"_s || cmd == "dlc"_s) && argc == 1 && parse_u32(argv[0], a))
    {
        bool value = cmd == "owns"_s ? Steam::is_subscribed_app(a) : Steam::is_dlc_installed(a);
        std::printf("%d\n", value);
        return 0;
    }
    else if (cmd == "progress"_s && argc == 3 && parse_u32(argv[1], a) && parse_u32(argv[2], b))
    {
        if (!wait_for_stats() || !Steam::indicate_achievement_progress(argv[0], a, b))
        {
            std::fprintf(stderr, "can't show progress for %s\n", argv[0]);
            return 1;
        }
        else
            return 0;
    }
    else if (cmd == "presence"_s && argc == 2)
    {
        if (!Steam::set_rich_presence(argv[0], argv[1]))
        {
            std::fprintf(stderr, "can't set rich presence %s\n", argv[0]);
            return 1;
        }
        else
            return 0;
    }
    else if (cmd == "global"_s && argc == 1)
        return print_global_achievement_percent(argv[0]);
    else if (cmd == "achievements"_s)
        return list_achievements();
    else if ((cmd == "unlock"_s || cmd == "clear"_s) && argc == 1)
        return unlock_or_clear_achievement(argv[0], cmd == "unlock"_s);
    else if (cmd == "stat"_s && argc == 1)
        return print_stat(argv[0]);
    else if (cmd == "cloud-ls"_s)
        return list_cloud_files();
    else if (cmd == "cloud-get"_s && (argc == 1 || argc == 2))
        return copy_cloud_file_out(argv[0], argc == 2 ? argv[1] : nullptr);
    else if (cmd == "cloud-put"_s && argc == 2)
        return copy_file_to_cloud(argv[0], argv[1]);
    else if (cmd == "cloud-rm"_s && argc == 1)
        return delete_cloud_file(argv[0]);
    else if (cmd == "self-test"_s)
        return run_self_test();
    else
    {
        std::fputs(usage, stderr);
        return 2;
    }
}

} // namespace

int main(int argc, char** argv)
{
    u32 app_id = 0;
    if (argc < 3 || std::from_chars(argv[1], argv[1] + std::strlen(argv[1]), app_id).ec != std::errc{} || !app_id)
    {
        std::fputs(usage, stderr);
        return 2;
    }
    // steamclient reads the app id from this variable.
    SetEnvironmentVariableA("SteamAppId", argv[1]);
    if (!Steam::init())
    {
        std::fprintf(stderr, "can't connect to Steam\n");
        return 1;
    }
    int status = run_command(argv[2], argc - 3, argv + 3);
    Steam::shutdown();
    return status;
}
