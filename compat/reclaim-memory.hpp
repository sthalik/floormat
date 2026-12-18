#pragma once

#ifdef _WIN32

namespace floormat {

// Each returns a Win32 error code, 0 on success. Each acts on the whole machine and needs an admin token.
u32 empty_working_sets() noexcept;
u32 empty_system_file_cache_working_set() noexcept;
u32 flush_modified_page_list() noexcept;
u32 purge_standby_list() noexcept;
u32 purge_priority_0_standby_list() noexcept;

} // namespace floormat

#endif
