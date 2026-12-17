#pragma once
#include <cr/ArrayView.h>
#include <cr/Optional.h>
#include <cr/String.h>
#include <cr/StringView.h>

namespace floormat::Steam {

// Every name passed in must be null-terminated. Stats and achievement calls fail
// until steamclient has fetched the stats, about 300 ms after a Steam session's first init().

enum class timeline_game_mode : i32 { playing = 1, staging, menus, loading_screen, };
enum class timeline_event_clip_priority : i32 { none = 1, standard, featured, };
enum class request_status : u8 { none, pending, succeeded, failed, };

// Returns true when Steam was asked to start app_id, and the caller should exit. Returns false when
// SteamAppId is set, which Steam does when it starts the game, or when steam_appid.txt holds an app id.
bool restart_app_if_necessary(u32 app_id) noexcept;
bool init() noexcept;
void shutdown() noexcept;
bool is_initialized() noexcept;
// Call once per frame. The overlay, shutdown and request status functions return what it last received.
void run_callbacks() noexcept;
bool is_overlay_enabled() noexcept;
// The game should pause while this is true.
bool is_overlay_active() noexcept;
// True once Steam has started exiting. Steam then sends the game's window a close request.
bool is_steam_shutting_down() noexcept;

u32 app_id() noexcept;
String persona_name() noexcept;
u64 steam_id() noexcept;
String current_game_language() noexcept;
bool is_subscribed_app(u32 app_id) noexcept;
bool is_dlc_installed(u32 app_id) noexcept;
bool set_rich_presence(StringView key, StringView value) noexcept;
void clear_rich_presence() noexcept;

// `dialog` is "friends", "community", "players", "settings", "officialgamegroup", "stats" or "achievements".
void activate_game_overlay(StringView dialog) noexcept;
void activate_game_overlay_to_web_page(StringView url) noexcept;
void activate_game_overlay_to_store(u32 app_id) noexcept;

bool has_timeline() noexcept;
void set_timeline_game_mode(timeline_game_mode mode) noexcept;
void set_timeline_tooltip(StringView description, float time_delta) noexcept;
void clear_timeline_tooltip(float time_delta) noexcept;
u64 add_timeline_event(StringView title, StringView description, StringView icon, u32 priority,
                       float start_offset_seconds, timeline_event_clip_priority clip_priority) noexcept;
void start_game_phase() noexcept;
void end_game_phase() noexcept;
void set_game_phase_id(StringView id) noexcept;

u32 num_achievements() noexcept;
String achievement_name(u32 index) noexcept;
Optional<bool> is_achievement_unlocked(StringView name) noexcept;
bool set_achievement(StringView name) noexcept;
bool indicate_achievement_progress(StringView name, u32 current, u32 max) noexcept;
bool clear_achievement(StringView name) noexcept;
Optional<i32> int_stat(StringView name) noexcept;
Optional<float> float_stat(StringView name) noexcept;
bool set_stat(StringView name, i32 value) noexcept;
bool set_stat(StringView name, float value) noexcept;
bool store_stats() noexcept;
// pending from a successful store_stats() call until Steam reports a result.
request_status stats_store_status() noexcept;
// Returns false when steamclient returned no call handle. A request already pending isn't sent again.
bool request_global_achievement_percentages() noexcept;
request_status global_achievement_percentages_status() noexcept;
// Returns the percentage of players who unlocked the achievement, once the request has succeeded.
Optional<float> global_achievement_percent(StringView name) noexcept;
// TODO: leaderboards. Finding one, uploading a score and downloading scores each return a Steam call result.
// Not done because floormat has nothing to rank yet.

bool is_cloud_enabled() noexcept;
bool has_cloud_file(StringView name) noexcept;
i32 cloud_file_size(StringView name) noexcept;
bool write_cloud_file(StringView name, ArrayView<const void> data) noexcept;
i32 read_cloud_file(StringView name, ArrayView<void> buf) noexcept;
bool delete_cloud_file(StringView name) noexcept;
u32 cloud_file_count() noexcept;
String cloud_file_name(u32 index) noexcept;

} // namespace floormat::Steam
