#include "impl.hpp"
#include "compat/assert.hpp"
#include "compat/debug.hpp"
#include "compat/path.hpp"
#include <cr/Optional.h>
#include <cr/String.h>
#ifdef _WIN32
#include "compat/scratch-buffer.inl"
#include "compat/utf8-to-utf16.hpp"
#include <direct.h>
#else
#include <unistd.h>
#endif

namespace floormat::detail::loader {

bool loader_impl::chdir(StringView pathname)
{
    fm_assert(pathname.flags() & StringViewFlag::NullTerminated);
#ifdef _WIN32
    floormat::ScratchBuffer<wchar_t> buffer;
    const int ret = ::_wchdir(utf8_to_utf16(buffer, pathname));
#else
    const int ret = ::chdir(pathname.data());
#endif
    if (ret)
    {
        auto err = error_string();
        Fatal{} << "chdir: can't change directory to" << quoted(pathname) << err;
    }
    return !ret;
}

StringView loader_impl::startup_directory() noexcept
{
    fm_debug_assert(!original_working_directory.isEmpty());
    return original_working_directory;
}

void loader_impl::set_application_working_directory()
{
    fm_assert(!original_working_directory);
    if (auto loc = Path::currentDirectory())
        original_working_directory = move(*loc);
    else
    {
        ERR << "can't get original working directory";
        original_working_directory = "."_s;
    }
    if (const auto loc = Path::executableLocation())
    {
        const String path = Path::path(Path::path(*loc));
        chdir(path) &&
        chdir("share/floormat"_s);
    }
    else
        Fatal{} << "can't find install prefix";
}

} // namespace floormat::detail::loader
