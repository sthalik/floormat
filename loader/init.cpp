#include "impl.hpp"

#ifdef _WIN32
#include <cstdio>
#include <io.h>
#include <fcntl.h>
#include <windows.h>
#if __has_include(<ntddk.h>)
#include <ntddk.h>
#else
extern "C" __declspec(dllimport) long WINAPI RtlGetVersion(PRTL_OSVERSIONINFOEXW);
#endif
#ifdef _MSC_VER
#pragma comment(lib, "ntdll.lib")
#endif
#if defined __GNUG__ || defined __clang__
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#endif // _WIN32

#ifdef __GLIBCXX__
#include <exception>
#endif

namespace floormat {
namespace {

#ifdef _WIN32
bool check_windows_build_number(unsigned major, unsigned minor, unsigned build)
{
    if (RTL_OSVERSIONINFOEXW rovi = {.dwOSVersionInfoSize = sizeof(rovi)}; !RtlGetVersion(&rovi))
        return rovi.dwMajorVersion > major ||
            rovi.dwMajorVersion == major && rovi.dwMinorVersion > minor ||
            rovi.dwMajorVersion == major && rovi.dwMinorVersion == minor && rovi.dwBuildNumber >= build;
    else
        return false;
}

void init_stdio()
{
    // Text mode writes \n as \r\n, which GNU Bash keeps in $(...) and read.
    // Without a std handle, _fileno() is -2 and _setmode() fails quietly.
    std::fflush(stdout);
    std::fflush(stderr);
    for (FILE* s : {stdin, stdout, stderr})
        (void)::_setmode(::_fileno(s), _O_BINARY);
}

void init_console()
{
    (void)::SetConsoleOutputCP(CP_UTF8);
    if (check_windows_build_number(10, 0, 17035))
        (void)::SetConsoleCP(CP_UTF8);
}
#endif

#ifdef _WIN32
[[maybe_unused]] bool _init_console = [] noexcept(false) {
    init_stdio();
    init_console();
    return false;
}();
#endif

} // namespace

bool detail::loader::system_init(loader_impl& L)
{

    bool ret = false;
    [[maybe_unused]] static const bool once = [](auto& loader, bool& done) {
#ifdef __GLIBCXX__
        std::set_terminate(__gnu_cxx::__verbose_terminate_handler);
#endif

        loader.set_application_working_directory();
        return done = true;
    }(L, ret);
    return ret;
}

} // namespace floormat
