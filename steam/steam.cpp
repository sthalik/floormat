#include "steam.hpp"
#include "compat/assert.hpp"
#include <bit>
#include <charconv>
#include <cr/StringView.h>
#include <windows.h>

namespace floormat::Steam {

namespace {

// Slot numbers were read from the flat-API exports of steam_api64.dll built 2025-11-17.
// x86 vtables use the same slots.
namespace client_slot {
constexpr u32 create_steam_pipe = 0, release_steam_pipe = 1, connect_to_global_user = 2, release_user = 4,
              get_generic_interface = 12, shutdown_if_all_pipes_closed = 22;
} // namespace client_slot

namespace user_stats_slot {
constexpr u32 get_stat_float = 0, get_stat_int32 = 1, set_stat_float = 2, set_stat_int32 = 3,
              get_achievement = 5, set_achievement = 6, clear_achievement = 7, store_stats = 9,
              get_num_achievements = 13, get_achievement_name = 14;
} // namespace user_stats_slot

namespace remote_storage_slot {
constexpr u32 file_write = 0, file_read = 1, file_delete = 6, file_exists = 13, get_file_size = 15,
              get_file_count = 18, get_file_name_and_size = 19, is_cloud_enabled_for_account = 21,
              is_cloud_enabled_for_app = 22;
} // namespace remote_storage_slot

namespace utils_slot {
constexpr u32 get_app_id = 9, run_frame = 14;
} // namespace utils_slot

namespace friends_slot {
constexpr u32 get_persona_name = 0;
} // namespace friends_slot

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

using create_interface_fn = void*(*)(const char* version, i32* return_code);
using get_callback_fn = bool(*)(i32 pipe, callback_message* message, u64* call);
using free_last_callback_fn = bool(*)(i32 pipe);

struct state
{
    HMODULE steamclient = nullptr;
    void* client = nullptr;
    void* user_stats = nullptr;
    void* remote_storage = nullptr;
    void* utils = nullptr;
    void* friends = nullptr;
    get_callback_fn get_callback = nullptr;
    free_last_callback_fn free_last_callback = nullptr;
    i32 pipe = 0;
    i32 user = 0;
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

} // namespace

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
    if (!create_interface || !st.get_callback || !st.free_last_callback)
        return shutdown(), false;
    st.client = create_interface("SteamClient023", nullptr);
    if (!st.client)
        return shutdown(), false;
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
    if (!st.utils || !st.friends || !st.user_stats || !st.remote_storage)
        return shutdown(), false;
    // steamclient reads the app id from SteamAppId or steam_appid.txt itself.
    u32 id = call_slot<u32>(st.utils, utils_slot::get_app_id);
    if (!id)
        return shutdown(), false;
    set_env_if_unset("SteamAppId", id);
    set_env_if_unset("SteamGameId", id & 0xffffff);
    set_env_if_unset("SteamOverlayGameId", id & 0xffffff);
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
        st.free_last_callback(st.pipe);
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
    return call_slot<bool>(st.user_stats, user_stats_slot::store_stats);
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
