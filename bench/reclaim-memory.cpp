#ifdef _WIN32
#include "compat/reclaim-memory.hpp"
#include "compat/strerror.hpp"
#include <string>
#include <cr/StringView.h>
#include <benchmark/benchmark.h>

namespace floormat {

namespace {

template<u32(*F)() noexcept>
void time_one_call(benchmark::State& state)
{
    for (auto _ : state)
    {
        if (const u32 error = F())
        {
            char buf[256];
            const auto message = get_win32_error_string(buf, error);
            state.SkipWithError(std::string{message.data(), message.size()});
            break;
        }
    }
}

void Empty_Working_Sets(benchmark::State& state)
{
    time_one_call<empty_working_sets>(state);
}

void Empty_System_File_Cache_Working_Set(benchmark::State& state)
{
    time_one_call<empty_system_file_cache_working_set>(state);
}

void Flush_Modified_Page_List(benchmark::State& state)
{
    time_one_call<flush_modified_page_list>(state);
}

void Purge_Standby_List(benchmark::State& state)
{
    time_one_call<purge_standby_list>(state);
}

void Purge_Priority_0_Standby_List(benchmark::State& state)
{
    time_one_call<purge_priority_0_standby_list>(state);
}

// Same order as `RAMMap64 -Ew && -Es && -Em && -Et && -E0`. Each call's time depends on the calls before it.
BENCHMARK(Empty_Working_Sets)->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(Empty_System_File_Cache_Working_Set)->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(Flush_Modified_Page_List)->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(Purge_Standby_List)->Iterations(1)->Unit(benchmark::kMillisecond);
BENCHMARK(Purge_Priority_0_Standby_List)->Iterations(1)->Unit(benchmark::kMillisecond);

} // namespace

} // namespace floormat

#endif
