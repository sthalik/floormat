#pragma once
#include <cr/ArrayView.h>
#include <cr/Optional.h>
#include <cr/String.h>
#include <cr/StringView.h>

namespace floormat::Steam {

// Every name passed in must be null-terminated. Stats and achievement calls fail
// until steamclient has fetched the stats, about 300 ms after a Steam session's first init().

bool init() noexcept;
void shutdown() noexcept;
bool is_initialized() noexcept;
void run_callbacks() noexcept;

u32 app_id() noexcept;
String persona_name() noexcept;

u32 num_achievements() noexcept;
String achievement_name(u32 index) noexcept;
Optional<bool> is_achievement_unlocked(StringView name) noexcept;
bool set_achievement(StringView name) noexcept;
bool clear_achievement(StringView name) noexcept;
Optional<i32> int_stat(StringView name) noexcept;
Optional<float> float_stat(StringView name) noexcept;
bool set_stat(StringView name, i32 value) noexcept;
bool set_stat(StringView name, float value) noexcept;
bool store_stats() noexcept;

bool is_cloud_enabled() noexcept;
bool has_cloud_file(StringView name) noexcept;
i32 cloud_file_size(StringView name) noexcept;
bool write_cloud_file(StringView name, ArrayView<const void> data) noexcept;
i32 read_cloud_file(StringView name, ArrayView<void> buf) noexcept;
bool delete_cloud_file(StringView name) noexcept;
u32 cloud_file_count() noexcept;
String cloud_file_name(u32 index) noexcept;

} // namespace floormat::Steam
