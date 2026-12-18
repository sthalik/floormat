#include "reclaim-memory.hpp"

#ifdef _WIN32
#include <bit>
#include <windows.h>

namespace floormat {

namespace {

// ntdll's SYSTEM_MEMORY_LIST_COMMAND values.
enum class memory_list_command : u32
{
    empty_working_sets = 2,
    flush_modified_page_list = 3,
    purge_standby_list = 4,
    purge_priority_0_standby_list = 5,
};

constexpr ULONG SystemMemoryListInformation = 80;

using NtSetSystemInformation_fn = LONG(NTAPI*)(ULONG, void*, ULONG);
using RtlNtStatusToDosError_fn = ULONG(NTAPI*)(LONG);

struct ntdll_functions
{
    NtSetSystemInformation_fn NtSetSystemInformation;
    RtlNtStatusToDosError_fn RtlNtStatusToDosError;
};

void enable_privilege(HANDLE token, const char* name) noexcept
{
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueA(nullptr, name, &tp.Privileges[0].Luid))
        AdjustTokenPrivileges(token, FALSE, &tp, sizeof tp, nullptr, nullptr);
}

void enable_privileges_once() noexcept
{
    [[maybe_unused]] static const bool is_attempted = [] {
        HANDLE token;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        {
            enable_privilege(token, "SeProfileSingleProcessPrivilege");
            enable_privilege(token, "SeIncreaseQuotaPrivilege");
            CloseHandle(token);
        }
        return true;
    }();
}

const ntdll_functions& get_ntdll_functions() noexcept
{
    static const ntdll_functions fns = [] {
        auto* dll = GetModuleHandleA("ntdll.dll");
        return ntdll_functions{
            std::bit_cast<NtSetSystemInformation_fn>(GetProcAddress(dll, "NtSetSystemInformation")),
            std::bit_cast<RtlNtStatusToDosError_fn>(GetProcAddress(dll, "RtlNtStatusToDosError")),
        };
    }();
    return fns;
}

u32 issue_memory_list_command(memory_list_command command) noexcept
{
    enable_privileges_once();
    const auto& fns = get_ntdll_functions();
    if (!fns.NtSetSystemInformation || !fns.RtlNtStatusToDosError)
        return ERROR_PROC_NOT_FOUND;
    auto value = (u32)command;
    const LONG status = fns.NtSetSystemInformation(SystemMemoryListInformation, &value, sizeof value);
    if (status >= 0)
        return 0;
    else
        return fns.RtlNtStatusToDosError(status);
}

} // namespace

u32 empty_working_sets() noexcept
{
    return issue_memory_list_command(memory_list_command::empty_working_sets);
}

u32 empty_system_file_cache_working_set() noexcept
{
    enable_privileges_once();
    if (SetSystemFileCacheSize((SIZE_T)-1, (SIZE_T)-1, 0))
        return 0;
    else
        return GetLastError();
}

u32 flush_modified_page_list() noexcept
{
    return issue_memory_list_command(memory_list_command::flush_modified_page_list);
}

u32 purge_standby_list() noexcept
{
    return issue_memory_list_command(memory_list_command::purge_standby_list);
}

u32 purge_priority_0_standby_list() noexcept
{
    return issue_memory_list_command(memory_list_command::purge_priority_0_standby_list);
}

} // namespace floormat

#endif
