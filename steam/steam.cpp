#include "steam.hpp"
#include "compat/assert.hpp"
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <cr/StringView.h>
#include <windows.h>
#include <shellapi.h>

namespace floormat::Steam {

namespace {

// Slot numbers were read from the flat-API exports of steam_api64.dll built 2025-11-17.
// x86 vtables use the same slots.
namespace client_slot {
constexpr u32 create_steam_pipe = 0, release_steam_pipe = 1, connect_to_global_user = 2, release_user = 4,
              get_generic_interface = 12, shutdown_if_all_pipes_closed = 22,
              set_check_callback_registered_in_process = 30;
} // namespace client_slot

namespace user_stats_slot {
constexpr u32 get_stat_float = 0, get_stat_int32 = 1, set_stat_float = 2, set_stat_int32 = 3,
              get_achievement = 5, set_achievement = 6, clear_achievement = 7, store_stats = 9,
              indicate_achievement_progress = 12, get_num_achievements = 13, get_achievement_name = 14,
              request_global_achievement_percentages = 33, get_achievement_achieved_percent = 36;
} // namespace user_stats_slot

namespace remote_storage_slot {
constexpr u32 file_write = 0, file_read = 1, file_delete = 6, file_exists = 13, get_file_size = 15,
              get_file_count = 18, get_file_name_and_size = 19, is_cloud_enabled_for_account = 21,
              is_cloud_enabled_for_app = 22;
} // namespace remote_storage_slot

namespace utils_slot {
constexpr u32 get_app_id = 9, run_frame = 14, is_overlay_enabled = 17;
} // namespace utils_slot

namespace friends_slot {
constexpr u32 get_persona_name = 0, activate_game_overlay = 27, activate_game_overlay_to_web_page = 29,
              activate_game_overlay_to_store = 30, set_rich_presence = 41, clear_rich_presence = 42;
} // namespace friends_slot

namespace user_slot {
constexpr u32 get_steam_id = 2;
} // namespace user_slot

namespace apps_slot {
constexpr u32 get_current_game_language = 4, is_subscribed_app = 6, is_dlc_installed = 7;
} // namespace apps_slot

namespace timeline_slot {
constexpr u32 set_timeline_tooltip = 0, clear_timeline_tooltip = 1, set_timeline_game_mode = 2,
              add_instantaneous_timeline_event = 3, start_game_phase = 10, end_game_phase = 11,
              set_game_phase_id = 12;
} // namespace timeline_slot

// MSVC passes `this` in ECX on x86 and as the first argument on x64. Calling slots as free functions keeps
// the compiler's own C++ ABI out of calls into steamclient.
template<typename R, typename... Args>
R call_slot(void* iface, u32 slot, Args... args) noexcept
{
#ifdef __i386__
    using fn = R(__thiscall*)(void*, Args...);
#else
    using fn = R(*)(void*, Args...);
#endif
    auto* const* vtable = *static_cast<fn* const*>(iface);
    return vtable[slot](iface, args...);
}

// CallbackMsg_t in Valve's headers.
struct callback_message
{
    i32 user;
    i32 id;
    const u8* payload;
    i32 payload_size;
};
static_assert(sizeof(callback_message) == (sizeof(void*) == 8 ? 24 : 16));

namespace callback_id {
constexpr i32 game_overlay_activated = 331, steam_api_call_completed = 703, steam_shutdown = 704,
              user_stats_stored = 1102, global_achievement_percentages_ready = 1110;
} // namespace callback_id

constexpr i32 result_ok = 1;

// SteamAPICallCompleted_t in Valve's docs.
struct steam_api_call_completed
{
    u64 call;
    i32 callback_id;
    u32 result_size;
};
static_assert(sizeof(steam_api_call_completed) == 16);

// UserStatsStored_t and GlobalAchievementPercentagesReady_t in Valve's docs.
struct game_id_and_result
{
    u64 game_id;
    i32 result;
};
static_assert(sizeof(game_id_and_result) == 16);

using create_interface_fn = void*(*)(const char* version, i32* return_code);
using get_callback_fn = bool(*)(i32 pipe, callback_message* message, u64* call);
using free_last_callback_fn = bool(*)(i32 pipe);
using get_api_call_result_fn = bool(*)(i32 pipe, u64 call, void* result, i32 result_size, i32 callback_id,
                                       bool* is_failed);

struct state
{
    HMODULE steamclient = nullptr;
    void* client = nullptr;
    void* user_stats = nullptr;
    void* remote_storage = nullptr;
    void* utils = nullptr;
    void* friends = nullptr;
    void* steam_user = nullptr;
    void* apps = nullptr;
    void* timeline = nullptr;
    get_callback_fn get_callback = nullptr;
    free_last_callback_fn free_last_callback = nullptr;
    get_api_call_result_fn get_api_call_result = nullptr;
    u64 global_achievement_percentages_call = 0;
    i32 pipe = 0;
    i32 user = 0;
    u32 app_id = 0;
    request_status stats_store_status = request_status::none;
    request_status global_achievement_percentages_status = request_status::none;
    bool is_overlay_active = false;
    bool is_steam_shutting_down = false;
    bool is_ready = false;
};

state st;

const char* name_ptr(StringView name) noexcept
{
    fm_assert(name.flags() & StringViewFlag::NullTerminated);
    return name.data();
}

// Same lookup as steam_api[64].dll. Steam leaves the value set after it exits, and init() then returns false.
HMODULE load_steamclient() noexcept
{
#ifdef __i386__
    constexpr wchar_t value[] = L"SteamClientDll";
#else
    constexpr wchar_t value[] = L"SteamClientDll64";
#endif
    wchar_t path[MAX_PATH * 2];
    DWORD size = sizeof path;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", value,
                     RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS || !*path)
        return nullptr;
    return LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

// Left loaded at shutdown, as steam_api[64].dll does.
void load_overlay_renderer() noexcept
{
#ifdef __i386__
    constexpr wchar_t name[] = L"gameoverlayrenderer.dll";
#else
    constexpr wchar_t name[] = L"gameoverlayrenderer64.dll";
#endif
    if (GetModuleHandleW(name))
        return;
    wchar_t path[MAX_PATH * 2];
    DWORD len = GetModuleFileNameW(st.steamclient, path, MAX_PATH * 2);
    if (!len || len >= MAX_PATH * 2)
        return;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash || (size_t)(slash + 1 - path) + std::size(name) > MAX_PATH * 2)
        return;
    wmemcpy(slash + 1, name, std::size(name));
    LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
}

template<typename T> T get_export(HMODULE dll, const char* name) noexcept
{
    return std::bit_cast<T>(GetProcAddress(dll, name));
}

void* get_interface(i32 user, const char* version) noexcept
{
    return call_slot<void*>(st.client, client_slot::get_generic_interface, user, st.pipe, version);
}

void set_env_if_unset(const char* name, u64 value) noexcept
{
    if (GetEnvironmentVariableA(name, nullptr, 0))
        return;
    char buf[24];
    auto [end, ec] = std::to_chars(buf, buf + sizeof buf - 1, value);
    *end = '\0';
    SetEnvironmentVariableA(name, buf);
}

template<typename T> Optional<T> read_payload(const callback_message& msg) noexcept
{
    if (msg.payload_size < (i32)sizeof(T))
        return {};
    T value;
    std::memcpy(&value, msg.payload, sizeof(T));
    return value;
}

request_status status_from_result(i32 result) noexcept
{
    return result == result_ok ? request_status::succeeded : request_status::failed;
}

void handle_callback(const callback_message& msg) noexcept
{
    switch (msg.id)
    {
    case callback_id::game_overlay_activated:
        if (msg.payload_size >= 1)
            st.is_overlay_active = msg.payload[0] != 0;
        break;
    case callback_id::steam_shutdown:
        st.is_steam_shutting_down = true;
        break;
    case callback_id::user_stats_stored:
        if (auto p = read_payload<game_id_and_result>(msg);
            p && p->game_id == st.app_id && st.stats_store_status == request_status::pending)
            st.stats_store_status = status_from_result(p->result);
        break;
    case callback_id::steam_api_call_completed:
        if (auto p = read_payload<steam_api_call_completed>(msg);
            p && st.global_achievement_percentages_call && p->call == st.global_achievement_percentages_call)
        {
            game_id_and_result result{};
            bool is_failed = true;
            bool is_read = st.get_api_call_result(st.pipe, p->call, &result, sizeof result,
                                                  callback_id::global_achievement_percentages_ready, &is_failed);
            st.global_achievement_percentages_call = 0;
            st.global_achievement_percentages_status =
                is_read && !is_failed ? status_from_result(result.result) : request_status::failed;
        }
        break;
    }
}

} // namespace

bool restart_app_if_necessary(u32 app_id) noexcept
{
    if (!app_id)
        return false;
    char env[32];
    DWORD len = GetEnvironmentVariableA("SteamAppId", env, sizeof env);
    if (len && len < sizeof env && std::strtoul(env, nullptr, 10))
        return false;
    if (FILE* f = std::fopen("steam_appid.txt", "rb"))
    {
        char buf[256] = {};
        std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        if (std::strtoul(buf, nullptr, 10))
            return false;
    }
    wchar_t url[32];
    swprintf(url, std::size(url), L"steam://run/%u", app_id);
    return (INT_PTR)ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL) > 32;
}

bool init() noexcept
{
    if (st.is_ready)
        return true;
    st.steamclient = load_steamclient();
    if (!st.steamclient)
        return false;
    auto create_interface = get_export<create_interface_fn>(st.steamclient, "CreateInterface");
    st.get_callback = get_export<get_callback_fn>(st.steamclient, "Steam_BGetCallback");
    st.free_last_callback = get_export<free_last_callback_fn>(st.steamclient, "Steam_FreeLastCallback");
    st.get_api_call_result = get_export<get_api_call_result_fn>(st.steamclient, "Steam_GetAPICallResult");
    if (!create_interface || !st.get_callback || !st.free_last_callback || !st.get_api_call_result)
        return shutdown(), false;
    st.client = create_interface("SteamClient023", nullptr);
    if (!st.client)
        return shutdown(), false;
    // Null, as SteamAPI_ManualDispatch_Init passes.
    call_slot<void>(st.client, client_slot::set_check_callback_registered_in_process, (void*)nullptr);
    st.pipe = call_slot<i32>(st.client, client_slot::create_steam_pipe);
    if (!st.pipe)
        return shutdown(), false;
    st.user = call_slot<i32>(st.client, client_slot::connect_to_global_user, st.pipe);
    if (!st.user)
        return shutdown(), false;
    st.utils = get_interface(0, "SteamUtils010");
    st.friends = get_interface(st.user, "SteamFriends018");
    st.user_stats = get_interface(st.user, "STEAMUSERSTATS_INTERFACE_VERSION013");
    st.remote_storage = get_interface(st.user, "STEAMREMOTESTORAGE_INTERFACE_VERSION016");
    st.steam_user = get_interface(st.user, "SteamUser023");
    st.apps = get_interface(st.user, "STEAMAPPS_INTERFACE_VERSION008");
    if (!st.utils || !st.friends || !st.user_stats || !st.remote_storage || !st.steam_user || !st.apps)
        return shutdown(), false;
    // Older Steam clients have no timeline.
    st.timeline = get_interface(st.user, "STEAMTIMELINE_INTERFACE_V004");
    // steamclient reads the app id from SteamAppId or steam_appid.txt itself.
    u32 id = call_slot<u32>(st.utils, utils_slot::get_app_id);
    if (!id)
        return shutdown(), false;
    set_env_if_unset("SteamAppId", id);
    set_env_if_unset("SteamGameId", id & 0xffffff);
    set_env_if_unset("SteamOverlayGameId", id & 0xffffff);
    st.app_id = id;
    load_overlay_renderer();
    st.is_ready = true;
    return true;
}

void shutdown() noexcept
{
    if (st.user)
        call_slot<void>(st.client, client_slot::release_user, st.pipe, st.user);
    if (st.pipe)
        call_slot<bool>(st.client, client_slot::release_steam_pipe, st.pipe);
    if (st.client)
        call_slot<bool>(st.client, client_slot::shutdown_if_all_pipes_closed);
    if (st.steamclient)
        FreeLibrary(st.steamclient);
    st = {};
}

bool is_initialized() noexcept { return st.is_ready; }

void run_callbacks() noexcept
{
    fm_assert(is_initialized());
    call_slot<void>(st.utils, utils_slot::run_frame);
    callback_message msg;
    u64 call;
    while (st.get_callback(st.pipe, &msg, &call))
    {
        handle_callback(msg);
        st.free_last_callback(st.pipe);
    }
}

bool is_overlay_active() noexcept
{
    fm_assert(is_initialized());
    return st.is_overlay_active;
}

bool is_steam_shutting_down() noexcept
{
    fm_assert(is_initialized());
    return st.is_steam_shutting_down;
}

bool is_overlay_enabled() noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.utils, utils_slot::is_overlay_enabled);
}

u32 app_id() noexcept
{
    fm_assert(is_initialized());
    return call_slot<u32>(st.utils, utils_slot::get_app_id);
}

String persona_name() noexcept
{
    fm_assert(is_initialized());
    return String{call_slot<const char*>(st.friends, friends_slot::get_persona_name)};
}

u64 steam_id() noexcept
{
    fm_assert(is_initialized());
    u64 id = 0;
    call_slot<u64*>(st.steam_user, user_slot::get_steam_id, &id);
    return id;
}

String current_game_language() noexcept
{
    fm_assert(is_initialized());
    return String{call_slot<const char*>(st.apps, apps_slot::get_current_game_language)};
}

bool is_subscribed_app(u32 app_id) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.apps, apps_slot::is_subscribed_app, app_id);
}

bool is_dlc_installed(u32 app_id) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.apps, apps_slot::is_dlc_installed, app_id);
}

bool set_rich_presence(StringView key, StringView value) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.friends, friends_slot::set_rich_presence, name_ptr(key), name_ptr(value));
}

void clear_rich_presence() noexcept
{
    fm_assert(is_initialized());
    call_slot<void>(st.friends, friends_slot::clear_rich_presence);
}

void activate_game_overlay(StringView dialog) noexcept
{
    fm_assert(is_initialized());
    call_slot<void>(st.friends, friends_slot::activate_game_overlay, name_ptr(dialog));
}

void activate_game_overlay_to_web_page(StringView url) noexcept
{
    fm_assert(is_initialized());
    call_slot<void>(st.friends, friends_slot::activate_game_overlay_to_web_page, name_ptr(url), i32{0});
}

void activate_game_overlay_to_store(u32 app_id) noexcept
{
    fm_assert(is_initialized());
    call_slot<void>(st.friends, friends_slot::activate_game_overlay_to_store, app_id, i32{0});
}

bool has_timeline() noexcept
{
    fm_assert(is_initialized());
    return st.timeline;
}

void set_timeline_game_mode(timeline_game_mode mode) noexcept
{
    fm_assert(has_timeline());
    call_slot<void>(st.timeline, timeline_slot::set_timeline_game_mode, (i32)mode);
}

void set_timeline_tooltip(StringView description, float time_delta) noexcept
{
    fm_assert(has_timeline());
    call_slot<void>(st.timeline, timeline_slot::set_timeline_tooltip, name_ptr(description), time_delta);
}

void clear_timeline_tooltip(float time_delta) noexcept
{
    fm_assert(has_timeline());
    call_slot<void>(st.timeline, timeline_slot::clear_timeline_tooltip, time_delta);
}

u64 add_timeline_event(StringView title, StringView description, StringView icon, u32 priority,
                       float start_offset_seconds, timeline_event_clip_priority clip_priority) noexcept
{
    fm_assert(has_timeline());
    return call_slot<u64>(st.timeline, timeline_slot::add_instantaneous_timeline_event, name_ptr(title),
                          name_ptr(description), name_ptr(icon), priority, start_offset_seconds,
                          (i32)clip_priority);
}

void start_game_phase() noexcept
{
    fm_assert(has_timeline());
    call_slot<void>(st.timeline, timeline_slot::start_game_phase);
}

void end_game_phase() noexcept
{
    fm_assert(has_timeline());
    call_slot<void>(st.timeline, timeline_slot::end_game_phase);
}

void set_game_phase_id(StringView id) noexcept
{
    fm_assert(has_timeline());
    call_slot<void>(st.timeline, timeline_slot::set_game_phase_id, name_ptr(id));
}

u32 num_achievements() noexcept
{
    fm_assert(is_initialized());
    return call_slot<u32>(st.user_stats, user_stats_slot::get_num_achievements);
}

String achievement_name(u32 index) noexcept
{
    fm_assert(is_initialized());
    const char* name = call_slot<const char*>(st.user_stats, user_stats_slot::get_achievement_name, index);
    return name ? String{name} : String{};
}

Optional<bool> is_achievement_unlocked(StringView name) noexcept
{
    fm_assert(is_initialized());
    bool unlocked = false;
    if (call_slot<bool>(st.user_stats, user_stats_slot::get_achievement, name_ptr(name), &unlocked))
        return unlocked;
    else
        return {};
}

bool set_achievement(StringView name) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.user_stats, user_stats_slot::set_achievement, name_ptr(name));
}

bool indicate_achievement_progress(StringView name, u32 current, u32 max) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.user_stats, user_stats_slot::indicate_achievement_progress, name_ptr(name),
                           current, max);
}

bool clear_achievement(StringView name) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.user_stats, user_stats_slot::clear_achievement, name_ptr(name));
}

Optional<i32> int_stat(StringView name) noexcept
{
    fm_assert(is_initialized());
    i32 value = 0;
    if (call_slot<bool>(st.user_stats, user_stats_slot::get_stat_int32, name_ptr(name), &value))
        return value;
    else
        return {};
}

Optional<float> float_stat(StringView name) noexcept
{
    fm_assert(is_initialized());
    float value = 0;
    if (call_slot<bool>(st.user_stats, user_stats_slot::get_stat_float, name_ptr(name), &value))
        return value;
    else
        return {};
}

bool set_stat(StringView name, i32 value) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.user_stats, user_stats_slot::set_stat_int32, name_ptr(name), value);
}

bool set_stat(StringView name, float value) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.user_stats, user_stats_slot::set_stat_float, name_ptr(name), value);
}

bool store_stats() noexcept
{
    fm_assert(is_initialized());
    bool is_sent = call_slot<bool>(st.user_stats, user_stats_slot::store_stats);
    if (is_sent)
        st.stats_store_status = request_status::pending;
    return is_sent;
}

request_status stats_store_status() noexcept
{
    fm_assert(is_initialized());
    return st.stats_store_status;
}

bool request_global_achievement_percentages() noexcept
{
    fm_assert(is_initialized());
    if (st.global_achievement_percentages_call)
        return true;
    u64 call = call_slot<u64>(st.user_stats, user_stats_slot::request_global_achievement_percentages);
    if (!call)
        return false;
    else
    {
        st.global_achievement_percentages_call = call;
        st.global_achievement_percentages_status = request_status::pending;
        return true;
    }
}

request_status global_achievement_percentages_status() noexcept
{
    fm_assert(is_initialized());
    return st.global_achievement_percentages_status;
}

Optional<float> global_achievement_percent(StringView name) noexcept
{
    fm_assert(is_initialized());
    float percent = 0;
    if (call_slot<bool>(st.user_stats, user_stats_slot::get_achievement_achieved_percent, name_ptr(name),
                        &percent))
        return percent;
    else
        return {};
}

bool is_cloud_enabled() noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.remote_storage, remote_storage_slot::is_cloud_enabled_for_account) &&
           call_slot<bool>(st.remote_storage, remote_storage_slot::is_cloud_enabled_for_app);
}

bool has_cloud_file(StringView name) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.remote_storage, remote_storage_slot::file_exists, name_ptr(name));
}

i32 cloud_file_size(StringView name) noexcept
{
    fm_assert(is_initialized());
    return call_slot<i32>(st.remote_storage, remote_storage_slot::get_file_size, name_ptr(name));
}

bool write_cloud_file(StringView name, ArrayView<const void> data) noexcept
{
    fm_assert(is_initialized());
    fm_assert(data.size() <= (usize)INT32_MAX);
    return call_slot<bool>(st.remote_storage, remote_storage_slot::file_write, name_ptr(name),
                           data.data(), (i32)data.size());
}

i32 read_cloud_file(StringView name, ArrayView<void> buf) noexcept
{
    fm_assert(is_initialized());
    fm_assert(buf.size() <= (usize)INT32_MAX);
    return call_slot<i32>(st.remote_storage, remote_storage_slot::file_read, name_ptr(name),
                          buf.data(), (i32)buf.size());
}

u32 cloud_file_count() noexcept
{
    fm_assert(is_initialized());
    return (u32)call_slot<i32>(st.remote_storage, remote_storage_slot::get_file_count);
}

String cloud_file_name(u32 index) noexcept
{
    fm_assert(is_initialized());
    i32 size;
    const char* name = call_slot<const char*>(st.remote_storage, remote_storage_slot::get_file_name_and_size,
                                              (i32)index, &size);
    return name ? String{name} : String{};
}

bool delete_cloud_file(StringView name) noexcept
{
    fm_assert(is_initialized());
    return call_slot<bool>(st.remote_storage, remote_storage_slot::file_delete, name_ptr(name));
}

} // namespace floormat::Steam
