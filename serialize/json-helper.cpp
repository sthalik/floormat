#include "json-helper.hpp"
#include "compat/assert.hpp"
#include "compat/atomic.hpp"
#include "compat/exception.hpp"
#include "compat/strerror.hpp"
#include "compat/thread-id.hpp"
#include "loader/loader.hpp"
#include "compat/slab-allocator.inl"
#include <concepts>
#include <fstream>

namespace floormat {

constinit slab::memory_resource<json_tag> json_memory_resource;
static_assert(std::is_empty_v<json_allocator<char>> && std::is_default_constructible_v<json_allocator<char>>);
static_assert(!std::is_constructible_v<json_allocator<char>, slab::memory_resource<json_tag>*>);

namespace {

constinit volatile u64 first_caller_thread_id = 0;

template<std::derived_from<std::basic_ios<char>> T, std::ios_base::openmode mode>
T open_stream(StringView filename)
{
    T s;
    errno = 0;
    s.open(filename.data(), mode);
    if (!s.good())
    {
        const auto mode_str = (mode & std::ios_base::out) == std::ios_base::out ? "writing"_s : "reading"_s;
        char errbuf[128];
        fm_throw("can't open file '{}' for {}: {}", filename, mode_str, get_error_string(errbuf));
    }
    return s;
}

} // namespace

void json_helper::assert_on_first_caller_thread() noexcept
{
    const u64 id = curthread_id();
    u64 expected = 0;
    if (!atomic_compare_exchange(&first_caller_thread_id, expected, id, memory_order::relaxed) && expected != id)
        fm_abort("json_helper called from two threads, but json_memory_resource is single_threaded");
}

auto json_helper::from_json_(StringView filename) noexcept(false) -> nlohmann_json
{
    fm_assert(!loader_::maybe_init_system());
    assert_on_first_caller_thread();
    nlohmann_json j;
    auto s = open_stream<std::ifstream, std::ios_base::in>(filename);
    s >> j;
    if (s.bad() || !s.eof() && s.fail())
    {
        char errbuf[128];
        fm_throw("input/output error while {} '{}': {}", filename, "reading"_s, get_error_string(errbuf));
    }
    return j;
}

void json_helper::to_json_(const nlohmann_json& j, StringView filename) noexcept(false)
{
    assert_on_first_caller_thread();
    auto s = open_stream<std::ofstream, std::ios_base::out | std::ios_base::binary>(filename);
    s << j.dump(2, ' ') << "\n";
    s.flush();
    if (!s.good())
    {
        char errbuf[128];
        fm_throw("input/output error while {} '{}': {}", filename, "writing"_s, get_error_string(errbuf));
    }
}

} // namespace floormat
