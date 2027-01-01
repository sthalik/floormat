#include "defs.hpp"
#if fm_ASAN && defined __linux__ && !defined __clang__
#include <unistd.h>
#ifdef _SC_SIGSTKSZ
extern "C" long __sysconf(int name) noexcept;

// GCC 16.2's libasan overflows its 32 KiB signal stacks reporting a SEGV. It allocates 4 times what this returns.
// https://github.com/ianlancetaylor/libbacktrace/issues/155
extern "C" [[gnu::visibility("default")]] long sysconf(int name) noexcept
{
    if (name == _SC_SIGSTKSZ)
        return 256*1024;
    else
        return __sysconf(name);
}
#endif
#endif
