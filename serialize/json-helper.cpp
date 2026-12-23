#include "json-helper.hpp"
#include "compat/assert.hpp"
#include "compat/atomic.hpp"
#include "compat/exception.hpp"
#include "compat/path.hpp"
#include "compat/scratch-buffer.inl"
#include "compat/strerror.hpp"
#include "compat/thread-id.hpp"
#include "loader/loader.hpp"
#include "compat/slab-allocator.inl"
#include <fstream>

namespace floormat {

constinit slab::memory_resource<json_tag> json_memory_resource;
static_assert(std::is_empty_v<json_allocator<char>> && std::is_default_constructible_v<json_allocator<char>>);
static_assert(!std::is_constructible_v<json_allocator<char>, slab::memory_resource<json_tag>*>);

namespace {

constinit volatile u64 first_caller_thread_id = 0;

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
    ScratchBuffer<char> buffer;
    if (!Path::read(buffer, filename))
    {
        char errbuf[128];
        fm_throw("can't read file '{}': {}", filename, get_error_string(errbuf));
    }
    return nlohmann_json::parse(buffer.begin(), buffer.end());
}

void json_helper::to_json_(const nlohmann_json& j, StringView filename) noexcept(false)
{
    assert_on_first_caller_thread();
    std::ofstream s;
    errno = 0;
    s.open(filename.data(), std::ios_base::out | std::ios_base::binary);
    if (!s.good())
    {
        char errbuf[128];
        fm_throw("can't open file '{}' for writing: {}", filename, get_error_string(errbuf));
    }
    s << j.dump(2, ' ') << "\n";
    s.flush();
    if (!s.good())
    {
        char errbuf[128];
        fm_throw("input/output error while {} '{}': {}", filename, "writing"_s, get_error_string(errbuf));
    }
}

} // namespace floormat
