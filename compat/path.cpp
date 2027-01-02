/*
    This file is part of Corrade.

    Copyright © 2007, 2008, 2009, 2010, 2011, 2012, 2013, 2014, 2015, 2016,
                2017, 2018, 2019, 2020, 2021, 2022, 2023, 2024, 2025, 2026
              Vladimír Vondruš <mosra@centrum.cz>
    Copyright © 2019, 2020 Jonathan Hale <squareys@googlemail.com>
    Copyright © 2022 William JCM <w.jcm59@gmail.com>

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included
    in all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
    THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#include "path.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio> /* std::fopen(), FILE, std::remove(), std::rename() */

/* Checking for API level on Android */
#ifdef CORRADE_TARGET_ANDROID
#include <android/api-level.h>
#endif

/* Unix memory mapping, library location */
#ifdef CORRADE_TARGET_UNIX
#include <fcntl.h>
#include <sys/mman.h>
#include <dlfcn.h> /* dladdr(), needs also -ldl */
#include <pwd.h> /* getpwuid_r() */
#endif

/* Unix, Emscripten file & directory access */
#if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
#include <cstdlib> /* std::getenv(), mkstemps() */
#include <cstring>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#ifdef CORRADE_TARGET_APPLE
#include <mach-o/dyld.h>
#endif
#endif

/* For executableLocation() on FreeBSD */
#ifdef CORRADE_TARGET_FREEBSD
#include <climits> /* PATH_MAX */
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

/* Windows */
/** @todo remove the superfluous includes when mingw is fixed (otherwise causes undefined EXTERN_C error) */
#ifdef CORRADE_TARGET_WINDOWS
#ifdef __MINGW32__
/* For SHGetKnownFolderPath() on MinGW: https://stackoverflow.com/a/59033437 */
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x06000000
#endif
#include <wtypes.h>
#include <windef.h>
#include <wincrypt.h>
#include <ntdef.h>
#include <basetyps.h>
#endif
#include <shlobj.h>
#include <io.h>
#endif

#include <cr/Array.h>
#include <cr/Debug.h>
#include <cr/GrowableArray.h>
#include <cr/Optional.h>
#include <cr/Pair.h>
#include <cr/ScopeGuard.h>
#include <cr/String.h>
#include <cr/StringIterable.h>
#include "scratch-buffer.hpp"
#include "stl/algorithm/reverse.hpp"
#include "stl/algorithm/sort.hpp"

/* Not using CORRADE_TARGET_UNIX, because that is a superset */
#if defined(__unix__) || defined(CORRADE_TARGET_EMSCRIPTEN) || defined(CORRADE_TARGET_WINDOWS)
#include <Corrade/Utility/String.h> /* lowercase(), replaceAll() on Windows */
#endif

#ifdef CORRADE_TARGET_APPLE
#include <Corrade/Utility/System.h> /* isSandboxed() */
#endif

/* errno and GetLastError() stringifiers */
#if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN) || defined(CORRADE_TARGET_WINDOWS)
#include <Corrade/Utility/Implementation/ErrorString.h>
#endif

/* Unicode helpers for Windows */
#ifdef CORRADE_TARGET_WINDOWS
#include "utf16.hpp"
#endif

#ifdef CORRADE_TARGET_EMSCRIPTEN
/* Implemented in Utility.js.in, used in fromNativeSeparators(),
   toNativeSeparators() and join() */
extern "C" {
    bool corradeUtilityIsNodeOnWindows();
}
#endif

namespace floormat::Path {

using namespace Containers::Literals;

#if defined(CORRADE_TARGET_WINDOWS) || defined(CORRADE_TARGET_EMSCRIPTEN)
Containers::String fromNativeSeparators(Containers::String path) {
    /* Windows converts no / after exactly \\?\, so they'd make another path */
    if(path.hasPrefix("\\\\?\\"_s))
        return path;

    return
        #ifdef CORRADE_TARGET_EMSCRIPTEN
        corradeUtilityIsNodeOnWindows() ?
        #endif
        Utility::String::replaceAll(Utility::move(path), '\\', '/')
        #ifdef CORRADE_TARGET_EMSCRIPTEN
        : Utility::move(path)
        #endif
        ;
}
#else
Containers::StringView fromNativeSeparators(const Containers::StringView path) {
    return path;
}
#endif

#if defined(CORRADE_TARGET_WINDOWS) || defined(CORRADE_TARGET_EMSCRIPTEN)
Containers::String toNativeSeparators(Containers::String path) {
    return
        #ifdef CORRADE_TARGET_EMSCRIPTEN
        corradeUtilityIsNodeOnWindows() ?
        #endif
        Utility::String::replaceAll(Utility::move(path), '/', '\\')
        #ifdef CORRADE_TARGET_EMSCRIPTEN
        : Utility::move(path)
        #endif
        ;
}
#else
Containers::StringView toNativeSeparators(const Containers::StringView path) {
    return path;
}
#endif

namespace {

inline bool isRunningOnWindows() {
    #ifdef CORRADE_TARGET_WINDOWS
    return true;
    #elif defined(CORRADE_TARGET_EMSCRIPTEN)
    /* Asks Node.js through a call into JS, so only once */
    static const bool isRunning = corradeUtilityIsNodeOnWindows();
    return isRunning;
    #else
    return false;
    #endif
}

/* Windows converts no / after exactly \\?\, so only \ separates there */
bool isExtendedLengthPath(const Containers::StringView path) {
    return isRunningOnWindows() && path.hasPrefix("\\\\?\\"_s);
}

bool isSeparator(const char c, const bool isExtendedLength) {
    return c == '\\' ? isRunningOnWindows() : c == '/' && !isExtendedLength;
}

std::size_t componentSize(const Containers::StringView path, const bool isExtendedLength) {
    std::size_t i = 0;
    while(i != path.size() && !isSeparator(path[i], isExtendedLength))
        ++i;
    return i;
}

/* Returns the size of server/share at the start of path, or 0 if either name
   is missing */
std::size_t serverShareSize(const Containers::StringView path, const bool isExtendedLength) {
    const std::size_t server = componentSize(path, isExtendedLength);
    if(server == 0 || server == path.size())
        return 0;
    const std::size_t share = componentSize(path.exceptPrefix(server + 1), isExtendedLength);
    return share ? server + 1 + share : 0;
}

/** @todo might also want to check for Unicode characters in drive name
    https://www.ryanliptak.com/blog/windows-drive-letters-are-not-limited-to-a-z/ */
bool hasDriveLetter(const Containers::StringView path) {
    return path.size() >= 2 && (path[0] | 0x20) >= 'a' && (path[0] | 0x20) <= 'z' && path[1] == ':';
}

/* Returns the size of the root and the separators after it. On Windows it
   can be a drive letter, a UNC share or a device path. */
std::size_t rootSize(const Containers::StringView path, const bool isExtendedLength) {
    std::size_t size = 0;
    if(isRunningOnWindows()) {
        if(path.size() >= 4 && isSeparator(path[0], isExtendedLength) && isSeparator(path[1], isExtendedLength) && (path[2] == '?' || path[2] == '.') && isSeparator(path[3], isExtendedLength)) {
            const Containers::StringView device = path.exceptPrefix(4);
            if(device.size() >= 4 && (device[0] | 0x20) == 'u' && (device[1] | 0x20) == 'n' && (device[2] | 0x20) == 'c' && isSeparator(device[3], isExtendedLength)) {
                const std::size_t serverShare = serverShareSize(device.exceptPrefix(4), isExtendedLength);
                size = 4 + (serverShare ? 4 + serverShare : 0);
            } else
                size = 4 + componentSize(device, isExtendedLength);
        } else if(path.size() >= 2 && isSeparator(path[0], isExtendedLength) && isSeparator(path[1], isExtendedLength))
            size = 2 + serverShareSize(path.exceptPrefix(2), isExtendedLength);
        else if(hasDriveLetter(path))
            size = 2;
    }
    while(size != path.size() && isSeparator(path[size], isExtendedLength))
        ++size;
    return size;
}

}

Containers::Pair<Containers::StringView, Containers::StringView> split(const Containers::StringView path) {
    const bool isExtendedLength = isExtendedLengthPath(path);
    const std::size_t root = rootSize(path, isExtendedLength);

    /* Strip the trailing separators from head unless they're the root's */
    std::size_t tailBegin = path.size();
    while(tailBegin > root && !isSeparator(path[tailBegin - 1], isExtendedLength))
        --tailBegin;
    std::size_t headEnd = tailBegin;
    while(headEnd > root && isSeparator(path[headEnd - 1], isExtendedLength))
        --headEnd;
    return {path.prefix(headEnd), path.exceptPrefix(tailBegin)};
}

Containers::StringView path(const Containers::StringView filename) {
    /* Strictly speaking, constructing and then extracting the pair is
       unnecessary overhead, but dealing with the special cases in two places
       would only make it more prone to bugs with questionable perf benefits,
       so don't. */
    return split(filename).first();
}

Containers::StringView filename(const Containers::StringView path) {
    /* Same here */
    return split(path).second();
}

Containers::Pair<Containers::StringView, Containers::StringView> splitExtension(const Containers::StringView path) {
    const Containers::StringView filename = split(path).second();

    /* Find the last dot in the filename, or everything until the end if it's
       not there */
    Containers::StringView foundDot = filename.findLast('.');
    if(!foundDot)
        foundDot = filename.suffix(filename.end());

    /* As a special case, if there's dots are at the start of the filename
       (/root/.bashrc, dir/..), it's also an empty extension */
    if(foundDot) {
        bool initialDots = true;
        for(char i: filename.prefix(foundDot.begin())) if(i != '.') {
            initialDots = false;
            break;
        }
        if(initialDots)
            return {path.prefix(filename.end()), path.suffix(filename.end())};
    }

    return {path.prefix(foundDot.begin()), path.suffix(foundDot.begin())};
}

Containers::StringView join(ScratchBuffer<char>& buffer, const Containers::StringIterable& paths) {
    buffer.clear();
    for(std::size_t i = 0; i != paths.size(); ++i) {
        const Containers::StringView filename = paths[i];

        /* A filename with a root, drive-relative C:file included, replaces the
           path */
        if(rootSize(filename, isExtendedLengthPath(filename)))
            buffer.clear();
        if(buffer.empty()) {
            buffer.append_range(filename);
            continue;
        }

        const bool isExtendedLength = isExtendedLengthPath(buffer);
        if(!isSeparator(buffer.back(), isExtendedLength))
            buffer.push_back(isExtendedLength ? '\\' : '/');
        const std::uint32_t filenameBegin = buffer.size();
        buffer.append_range(filename);

        /* Windows converts no / after exactly \\?\ */
        if(isExtendedLength)
            for(std::uint32_t j = filenameBegin; j != buffer.size(); ++j)
                if(buffer[j] == '/')
                    buffer[j] = '\\';
    }

    return buffer;
}

Containers::String join(const Containers::StringIterable& paths) {
    ScratchBuffer<char> buffer;
    return join(buffer, paths);
}

Containers::String join(const Containers::StringView path, const Containers::StringView filename) {
    return join({path, filename});
}

bool exists(const Containers::StringView filename) {
    /* Sane platforms */
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    return access(Containers::String::nullTerminatedView(filename).data(), F_OK) == 0;

    /* Windows (not Store/Phone) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    ScratchBuffer<wchar_t> buffer;
    return GetFileAttributesW(utf8_to_utf16(buffer, filename)) != INVALID_FILE_ATTRIBUTES;

    /* Windows Store/Phone not implemented */
    #else
    static_cast<void>(filename);
    Error{} << "Path::exists(): not implemented on this platform";
    return false;
    #endif
}

namespace {

#if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
/* Used by size(), read(), copy() source and mapRead() to prevent really bad
   issues. For directories lseek() returns 9223372036854775807 (2^63 - 1, and
   thus causing an allocation failure) or maybe also 0 (and thus a silent
   error); fread() will always read 0 bytes no matter what lseek() reports.
   Such behavior is everything but useful. The lseek() value is also
   undocumented, so we can't just check the value to know we opened a
   directory: https://stackoverflow.com/a/65912203

   Thus a directory is explicitly checked on the file descriptor, and if it is,
   we fail. This doesn't need to be done when opening for writing (so write(),
   append(), copy() destination or map() / mapWrite), there the opening itself fails already. On Windows, opening directories fails in any case, so there
   we don't need to do anything either. */
bool isDirectory(const int fd) {
    #ifdef CORRADE_TARGET_IOS
    /* iOS used to return false for S_ISDIR() since Xcode 7.3 and including
       11.4, but as of Xcode 11.5, it returns true. Which is a totally crappy
       behavior, so we just return false always. Might be a simulator-specific
       bug, but as there's no official documented way to detect a simulator, I
       won't even bother. */
    static_cast<void>(fd);
    return false;
    #else
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISDIR(st.st_mode);
    #endif
}
#endif

}

bool isDirectory(const Containers::StringView path) {
    /* Compared to the internal isDirectory(std::FILE*) above, this calls the
       OS APIs directly with the filename and should be atomic and faster
       compared to first opening the file and then asking for attributes */

    #if defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /** @todo symlink support, https://stackoverflow.com/a/26354331 sounds
        crazy tho */
    ScratchBuffer<wchar_t> buffer;
    const DWORD fileAttributes = GetFileAttributesW(utf8_to_utf16(buffer, path));
    return fileAttributes != INVALID_FILE_ATTRIBUTES && (fileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    #elif defined(CORRADE_TARGET_IOS)
    /* iOS (in a Simulator, at least) used to return false for S_ISDIR() since
       Xcode 7.3 and including 11.4, but as of Xcode 11.5, it always returns
       true. Which is a totally crappy behavior, looking like stat() isn't even
       implemented. Might be a simulator-specific bug, but as there's no
       official documented way to detect a simulator, it's better to play it
       safe and return a non-random value always */
    static_cast<void>(path);
    return false;
    #elif defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    /* using stat() instead of lstat() as that follows symlinks and that's what
       is desired in most cases */
    struct stat st;
    return stat(Containers::String::nullTerminatedView(path).data(), &st) == 0 && S_ISDIR(st.st_mode);
    #else
    static_cast<void>(path);
    Error{} << "Path::isDirectory(): not implemented on this platform";
    return false;
    #endif
}

bool make(const Containers::StringView path) {
    if(!path)
        return true;

    /* Strip trailing separators unless they're the root's */
    const bool isExtendedLength = isExtendedLengthPath(path);
    const std::size_t root = rootSize(path, isExtendedLength);
    std::size_t size = path.size();
    while(size > root && isSeparator(path[size - 1], isExtendedLength))
        --size;
    if(size != path.size())
        return make(path.prefix(size));

    /* CreateDirectoryW() fails on an existing root with ERROR_ACCESS_DENIED */
    if(size == root && exists(path))
        return true;

    /* If parent directory doesn't exist, create it. That means two syscalls to
       create each parent (and two null-terminated string allocations on Unix /
       two UTF-16 conversions on Windows). I could also directly call into
       make() without checking exists() first, relying on mkdir() failing with
       EEXIST instead -- while that would save one syscall per path component
       that doesn't exist, for long paths that already exist (which is
       supposedly the more common scenario) it would mean mkdir() gets called
       once for each component instead of just one existence check for the
       parent and one mkdir() for the leaf directory. */
    const Containers::StringView parentPath = split(path).first();
    /* Can't use !isDirectory(parentPath) as it's not reliable on all platforms
       and could make the function fail even before attempting to create
       anything. With exists() the error message is slightly shittier if the
       parentPath is a file, but at least it doesn't fail. See the other use of
       isDirectory() below for more details. */
    if(parentPath.size() > root && !exists(parentPath) && !make(parentPath))
        return false;

    /* Create the leaf directory, return true if successfully created */
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN) || (defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT))
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    const Containers::String pathNullTerminated = Containers::String::nullTerminatedView(path);
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    ScratchBuffer<wchar_t> buffer;
    const wchar_t* const pathWide = utf8_to_utf16(buffer, path);
    #else
    #error
    #endif
    if(
        /* Unix, Emscripten */
        #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
        mkdir(pathNullTerminated.data(), 0777) == 0
        /* Windows (not Store/Phone) */
        #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
        CreateDirectoryW(pathWide, nullptr) != 0
        #else
        #error
        #endif
    )
        return true;

    /* If already exists, return false if it's not a directory */
    if(
        /* Unix, Emscripten */
        #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
        errno == EEXIST
        /* Windows (not Store/Phone) */
        #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
        GetLastError() == ERROR_ALREADY_EXISTS
        #else
        #error
        #endif
    ) {
        /* isDirectory() is known to work correctly only on Unix and
           Emscripten, not on iOS, and on Windows only partially, see the
           comments in the implementation above. The main goal is to have
           Path::make() work correctly in the happy cases, i.e. have it create
           the path if at all possible, and return true. In comparison, having
           it return `false` if the path exists but is a file, is only a
           nice-to-have behavior for rare scenarios. So skipping this extra
           check on platforms that can't detect a directory properly (and thus
           silently returning true even if the existing path may not be a
           directory) is not that of a big deal compared to failing always. */
        #if (defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)) || ((defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)) && !defined(CORRADE_TARGET_IOS))
        #if defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
        const DWORD fileAttributes = GetFileAttributesW(pathWide);
        #endif
        if(
            /* On iOS (Simulator at least) stat() is a no-op, returning random
               values, thus isDirectory() returns false for it */
            #if (defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)) && !defined(CORRADE_TARGET_IOS)
            !isDirectory(pathNullTerminated)
            /* On Windows isDirectory() doesn't treat symlinks properly yet,
               as a workaround we treat symlinks as "may be a directory as
               well" to not have a failure in case the path exists and is a
               symlink to a directory. Furthermore, INVALID_FILE_ATTRIBUTES
               contain the FILE_ATTRIBUTE_DIRECTORY bit for some reason -- so
               if it wouldn't check for INVALID_FILE_ATTRIBUTES first, files
               that fail to query would still be treated as "fine, it's a
               directory". */
            #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
            fileAttributes != INVALID_FILE_ATTRIBUTES &&
                /* No idea what a "directory reparse point" is, but
                    https://learn.microsoft.com/en-us/windows/win32/fileio/file-attribute-constants
                   says it's set for symlinks as well */
                !(fileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                !(fileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            #else
            #error
            #endif
        ) {
            Error{} << "Path::make():" << path << "exists but is not a directory";
            return false;
        }
        #endif

        return true;
    }

    Error err;
    err << "Path::make(): can't create" << path << Debug::nospace << ":";
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    Utility::Implementation::printErrnoErrorString(err, errno);
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    Utility::Implementation::printWindowsErrorString(err, GetLastError());
    #else
    #error
    #endif
    return false;
    #else
    Error{} << "Path::make(): not implemented on this platform";
    return false;
    #endif
}

bool remove(const Containers::StringView path) {
    /* Windows need special handling for Unicode, otherwise we can work with
       the standard std::remove() */
    #ifdef CORRADE_TARGET_WINDOWS
    ScratchBuffer<wchar_t> buffer;
    const wchar_t* const wpath = utf8_to_utf16(buffer, path);

    /* std::remove() can't remove directories on Windows */
    /** @todo how to implement this for RT? */
    #ifndef CORRADE_TARGET_WINDOWS_RT
    /* INVALID_FILE_ATTRIBUTES contain the FILE_ATTRIBUTE_DIRECTORY bit for
       some reason -- so if wouldn't check for INVALID_FILE_ATTRIBUTES,
       nonexistent files would be reported as "can't remove directory". */
    const DWORD attributes = GetFileAttributesW(wpath);
    if(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        if(!RemoveDirectoryW(wpath)) {
            Error err;
            err << "Path::remove(): can't remove directory" << path << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return false;
        }

        return true;
    }
    #endif

    /* Need to use nonstandard _wremove in order to handle Unicode properly */
    if(_wremove(wpath) != 0) {
        Error err;
        err << "Path::remove(): can't remove" << path << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    return true;
    #else
    /* std::remove() can't remove directories on Emscripten */
    #ifdef CORRADE_TARGET_EMSCRIPTEN
    struct stat st;
    /* using lstat() and not stat() as we care about the symlink, not the
       file/dir it points to */
    if(lstat(Containers::String::nullTerminatedView(path).data(), &st) == 0 && S_ISDIR(st.st_mode)) {
        if(rmdir(Containers::String::nullTerminatedView(path).data()) != 0) {
            Error err;
            err << "Path::remove(): can't remove directory" << path << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, errno);
            return false;
        }

        return true;
    }
    #endif

    if(std::remove(Containers::String::nullTerminatedView(path).data()) != 0) {
        Error err;
        err << "Path::remove(): can't remove" << path << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    return true;
    #endif
}

bool move(Containers::StringView from, Containers::StringView to) {
    #ifndef CORRADE_TARGET_WINDOWS
    if(std::rename(Containers::String::nullTerminatedView(from).data(),
                   Containers::String::nullTerminatedView(to).data()) != 0) {
        Error err;
        err << "Path::move(): can't move" << from << "to" << to << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    return true;

    /* Windows, except RT */
    /** @todo how to implement this for RT? */
    #elif !defined(CORRADE_TARGET_WINDOWS_RT)
    ScratchBuffer<wchar_t> fromBuffer, toBuffer;
    if(MoveFileExW(utf8_to_utf16(fromBuffer, from), utf8_to_utf16(toBuffer, to), MOVEFILE_REPLACE_EXISTING|MOVEFILE_COPY_ALLOWED) == 0) {
        Error err;
        err << "Path::move(): can't move" << from << "to" << to << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return false;
    }

    return true;

    /* Windows RT... sigh */
    #else
    static_cast<void>(from);
    static_cast<void>(to);
    Error{} << "Path::move(): not implemented on this platform";
    return false;
    #endif
}

#if defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
namespace {

Containers::Optional<Containers::String> moduleFileName(const HMODULE module, const char* const message) {
    /* Longest path Windows supports plus the null terminator. 64 kB, so not
       on the stack. */
    constexpr DWORD capacity = 32768;
    ScratchBuffer<wchar_t> path;
    path.resize(NoInit, capacity);
    /* Returns size *without* the null terminator, or the capacity if the path
       got truncated */
    const DWORD size = GetModuleFileNameW(module, path.data(), capacity);
    if(!size || size == capacity) {
        const DWORD error = GetLastError();
        Error err;
        err << message;
        Utility::Implementation::printWindowsErrorString(err, error);
        return {};
    }
    ScratchBuffer<char> buffer;
    return fromNativeSeparators(utf16_to_utf8(buffer, Containers::ArrayView<const wchar_t>{path.data(), size}));
}

}
#endif

#if defined(CORRADE_TARGET_UNIX) || (defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT))
Containers::Optional<Containers::String> libraryLocation(const void* address) {
    /* Linux (and macOS as well, even though Linux man pages don't mention that) */
    #ifdef CORRADE_TARGET_UNIX
    /* Otherwise GCC 4.8 loudly complains about missing initializers */
    Dl_info info{nullptr, nullptr, nullptr, nullptr};
    if(!dladdr(address, &info)) {
        Error{} << "Path::libraryLocation(): can't get library location";
        /* According to manpages, the dlerror is *never* available. But
            CORRADE_INTERNAL_ASSERT(!dlerror());
           seems to be a bad idea, since ThreadSanitizer can trigger it when
           address is null. Reproducible in PathTest::libraryLocationNull(). */
        return {};
    }

    return Containers::String{info.dli_fname};
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    HMODULE module{};
    if(!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const char*>(address), &module)) {
        Error err;
        err << "Path::libraryLocation(): can't get library location:";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }

    return moduleFileName(module, "Path::libraryLocation(): can't get library location:");
    #endif
}

Containers::Optional<Containers::String> libraryLocation(Implementation::FunctionPointer address) {
    return libraryLocation(address.address);
}
#endif

Containers::Optional<Containers::String> executableLocation() {
    /* Linux */
    #ifdef CORRADE_TARGET_LINUX
    /* Reallocate like hell until we have enough place to store the path. Can't
       use lstat because the /proc/self/exe symlink is not a real symlink and
       so stat::st_size returns 0. POSIX, WHAT THE HELL. */
    constexpr const char self[]{"/proc/self/exe"};
    ScratchBuffer<char> path;
    path.resize(NoInit, 1024);
    ssize_t size;
    while((size = readlink(self, path.data(), path.size())) == ssize_t(path.size()))
        path.resize(NoInit, path.size()*2);
    /* If this fails, /proc/self/exe is inaccessible. This might happen with
       overly restrictive VMs such as used to be the case with Docker on Mac in
       ~2024 (seemingly fixed since, but couldn't trace it to any actual
       upstream bug report or a changelog entry). A fallback solution in that
       case (that's done by Qt for example) could be to access `argv[0]`
       somehow and then iterate `PATH` one by one, trying to guess which
       location it could be. But that's very brittle and not 100% failproof
       either, so I'm not doing that. */
    if(size == -1) {
        Error err;
        err << "Path::executableLocation(): can't read" << self << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    /* readlink() doesn't null-terminate the path */
    CORRADE_INTERNAL_ASSERT(size);
    return Containers::String{path.data(), std::size_t(size)};

    /* OSX, iOS */
    #elif defined(CORRADE_TARGET_APPLE)
    /* Get path size (need to set it to 0 to avoid filling nullptr with random
       data and crashing, HAHA) */
    std::uint32_t size = 0;
    CORRADE_INTERNAL_ASSERT_OUTPUT(_NSGetExecutablePath(nullptr, &size) == -1);

    /* Allocate proper size and get the path. The size includes a null
       terminator which the String handles on its own, so subtract it */
    CORRADE_INTERNAL_ASSERT(size);
    Containers::String path{NoInit, size - 1};
    CORRADE_INTERNAL_ASSERT_OUTPUT(_NSGetExecutablePath(path.data(), &size) == 0);
    return path;

    /* FreeBSD */
    #elif defined(CORRADE_TARGET_FREEBSD)
    /* The kernel looks the path up again on each call, so a size queried
       first could be too small after a rename */
    char path[PATH_MAX];
    std::size_t size = sizeof(path);
    constexpr int mib[4]{CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    if(sysctl(mib, 4, path, &size, nullptr, 0) == -1) {
        const int error = errno;
        Error err;
        err << "Path::executableLocation(): can't get executable location:";
        Utility::Implementation::printErrnoErrorString(err, error);
        return {};
    }

    /* The size includes a null terminator which the String handles on its own,
       so subtract it */
    CORRADE_INTERNAL_ASSERT(size);
    return Containers::String{path, size - 1};

    /* Windows (not RT) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* Doesn't change while the process runs, so it's fetched only once */
    static const Containers::Optional<Containers::String> path = moduleFileName(nullptr, "Path::executableLocation(): can't get executable location:");
    return path;

    /* hardcoded for Emscripten */
    #elif defined(CORRADE_TARGET_EMSCRIPTEN)
    return Containers::String{"/app.js"_s};

    /* Not implemented */
    #else
    Error{} << "Path::executableLocation(): not implemented on this platform";
    return {};
    #endif
}

Containers::Optional<Containers::String> currentDirectory() {
    /* POSIX. Needs a shitty loop because ... ugh. */
    #ifdef CORRADE_TARGET_UNIX
    ScratchBuffer<char> path;
    path.resize(NoInit, 1024);
    while(!getcwd(path.data(), path.size())) {
        /* Unexpected error, exit. Can be for example ENOENT when current
           working directory gets deleted while the program is running. */
        if(errno != ERANGE) {
            Error err;
            err << "Path::currentDirectory():";
            Utility::Implementation::printErrnoErrorString(err, errno);
            return {};
        }

        /* Otherwise try again with larger buffer */
        path.resize(NoInit, path.size()*2);
    }

    return Containers::String{path.data()};

    /* Windows (not RT) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* A size query first would race with another thread changing the
       directory, so there's room for the longest path Windows has */
    constexpr DWORD capacity = 32768;
    ScratchBuffer<wchar_t> path;
    path.resize(NoInit, capacity);
    /* Returns size *without* the null terminator, or the size needed *with*
       it if the path doesn't fit */
    const DWORD size = GetCurrentDirectoryW(capacity, path.data());
    if(!size || size >= capacity) {
        const DWORD error = GetLastError();
        Error err;
        err << "Path::currentDirectory():";
        Utility::Implementation::printWindowsErrorString(err, error);
        return {};
    }
    ScratchBuffer<char> buffer;
    return fromNativeSeparators(utf16_to_utf8(buffer, Containers::ArrayView<const wchar_t>{path.data(), size}));

    /* Use the root path on Emscripten */
    #elif defined(CORRADE_TARGET_EMSCRIPTEN)
    return Containers::String{"/"_s};

    /* No clue elsewhere (and on Windows RT) */
    #else
    Error{} << "Path::currentDirectory(): not implemented on this platform";
    return {};
    #endif
}

#if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
namespace {

/* Returns the home directory from $HOME or else from the password database,
   and NullOpt if neither has an absolute path */
Containers::Optional<Containers::String> findHomeDirectory() {
    const char* const home = std::getenv("HOME");
    if(home && home[0] == '/')
        return Containers::String{home};

    #ifdef CORRADE_TARGET_UNIX
    struct passwd entry;
    struct passwd* found = nullptr;
    ScratchBuffer<char> buffer;
    buffer.resize(NoInit, 1024);
    while(getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found) == ERANGE)
        buffer.resize(NoInit, buffer.size()*2);
    if(found && found->pw_dir && found->pw_dir[0] == '/')
        return Containers::String{found->pw_dir};
    #endif

    return {};
}

}
#endif

Containers::Optional<Containers::String> homeDirectory() {
    /* Unix, Emscripten */
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    Containers::Optional<Containers::String> home = findHomeDirectory();
    if(!home)
        Error{} << "Path::homeDirectory(): neither $HOME nor the password database has an absolute path";
    return home;

    /* Windows (not Store/Phone) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    wchar_t* path = nullptr;
    /* This could fail for example with E_INVALIDARG for system accounts
       without a home folder */
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &path);
    /* The guard copies the pointer, so it's created only after the call. The
       string has to be freed even if the call fails. */
    Containers::ScopeGuard guard{path, CoTaskMemFree};
    if(result != S_OK) {
        Error err;
        err << "Path::homeDirectory(): can't retrieve FOLDERID_Profile:";
        Utility::Implementation::printWindowsErrorString(err, HRESULT_FACILITY(result) == FACILITY_WIN32 ? HRESULT_CODE(result) : DWORD(result));
        return {};
    }
    ScratchBuffer<char> buffer;
    return fromNativeSeparators(utf16_to_utf8(buffer, path));

    /* Other */
    #else
    Error{} << "Path::homeDirectory(): not implemented on this platform";
    return {};
    #endif
}

Containers::Optional<Containers::String> configurationDirectory(const Containers::StringView applicationName) {
    /* OSX, iOS */
    #ifdef CORRADE_TARGET_APPLE
    /* Not delegating into homeDirectory() as the (admittedly rare) error
       message would have a confusing source */
    const Containers::Optional<Containers::String> home = findHomeDirectory();
    if(!home) {
        Error{} << "Path::configurationDirectory(): neither $HOME nor the password database has an absolute path";
        return {};
    }

    return join({*home, "Library/Application Support"_s, applicationName});

    /* XDG-compliant Unix (not using CORRADE_TARGET_UNIX, because that is a
       superset), Emscripten */
    #elif defined(__unix__) || defined(CORRADE_TARGET_EMSCRIPTEN)
    const Containers::String lowercaseApplicationName = Utility::String::lowercase(applicationName);
    /* The XDG Base Directory Specification says to ignore a relative path */
    const char* const config = std::getenv("XDG_CONFIG_HOME");
    if(config && config[0] == '/')
        return join(config, lowercaseApplicationName);

    /* Not delegating into homeDirectory() as the (admittedly rare) error
       message would have a confusing source */
    const Containers::Optional<Containers::String> home = findHomeDirectory();
    if(!home) {
        Error{} << "Path::configurationDirectory(): neither $XDG_CONFIG_HOME, $HOME nor the password database has an absolute path";
        return {};
    }

    return join({*home, ".config"_s, lowercaseApplicationName});

    /* Windows (not Store/Phone) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    wchar_t* path = nullptr;
    /* This could fail for example with E_INVALIDARG for system accounts
       without a home folder */
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &path);
    /* Same as in homeDirectory() above */
    Containers::ScopeGuard guard{path, CoTaskMemFree};
    if(result != S_OK) {
        Error err;
        err << "Path::configurationDirectory(): can't retrieve FOLDERID_RoamingAppData:";
        Utility::Implementation::printWindowsErrorString(err, HRESULT_FACILITY(result) == FACILITY_WIN32 ? HRESULT_CODE(result) : DWORD(result));
        return {};
    }
    ScratchBuffer<char> buffer;
    return join(fromNativeSeparators(utf16_to_utf8(buffer, path)), applicationName);

    /* Other not implemented */
    #else
    static_cast<void>(applicationName);
    Error{} << "Path::configurationDirectory(): not implemented on this platform";
    return {};
    #endif
}

Containers::Optional<Containers::String> temporaryDirectory() {
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    /* Sandboxed OSX, iOS */
    #ifdef CORRADE_TARGET_APPLE
    if(Utility::System::isSandboxed()) {
        /* Not delegating into homeDirectory() as the (admittedly rare) error
           message would have a confusing source */
        const char* const home = std::getenv("HOME");
        if(!home) {
            Error{} << "Path::temporaryDirectory(): $HOME not available";
            return {};
        }

        return join(home, "tmp"_s);
    }
    #endif

    /* Android, you had to be special, right? */
    #ifdef CORRADE_TARGET_ANDROID
    return Containers::String{"/data/local/tmp"_s};
    #endif

    /* Common Unix, Emscripten */
    return Containers::String{"/tmp"_s};

    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* Windows */

    /* A size query first would race with another thread changing %TMP%. The
       path has at most MAX_PATH + 1 characters with its trailing backslash. */
    wchar_t path[MAX_PATH + 2];
    const DWORD size = GetTempPathW(Containers::arraySize(path), path);
    if(!size || size >= Containers::arraySize(path)) {
        const DWORD error = GetLastError();
        Error err;
        err << "Path::temporaryDirectory():";
        Utility::Implementation::printWindowsErrorString(err, error);
        return {};
    }

    /* Strip the trailing backslash unless it's the root's, as "C:" is the
       current directory of drive C */
    ScratchBuffer<char> buffer;
    Containers::StringView out = utf16_to_utf8(buffer, Containers::ArrayView<const wchar_t>{path, size});
    if(out.size() > rootSize(out, isExtendedLengthPath(out)))
        out = out.exceptSuffix(1);
    return fromNativeSeparators(out);
    #else
    Error{} << "Path::temporaryDirectory(): not implemented on this platform";
    return {};
    #endif
}

Containers::Pair<Containers::String, Containers::ScopeGuard> createTemporaryFile(const Containers::StringView prefix, const Containers::StringView suffix) {
    const Containers::Optional<Containers::String> directory = temporaryDirectory();
    if(!directory)
        return {Containers::String{}, Containers::ScopeGuard{NoCreate}};

    /* The guard points to the characters, which would move together with a
       String that isn't allocated */
    const auto withGuard = [](Containers::String&& path) {
        Containers::ScopeGuard guard{path.data(), [](char* p) { Path::remove(p); }};
        return Containers::Pair<Containers::String, Containers::ScopeGuard>{Utility::move(path), Utility::move(guard)};
    };

    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    Containers::String path{AllocatedInit, Containers::StringView{join(*directory, ""_s.join({prefix, "-XXXXXX"_s, suffix}))}};
    const int fd = mkstemps(path.data(), int(suffix.size()));
    if(fd != -1) {
        close(fd);
        return withGuard(Utility::move(path));
    }
    const int error = errno;
    Error err;
    err << "Path::createTemporaryFile(): can't create" << path << Debug::nospace << ":";
    Utility::Implementation::printErrnoErrorString(err, error);
    return {Containers::String{}, Containers::ScopeGuard{NoCreate}};

    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* Not GetTempFileNameW(), which uses only three characters of the prefix
       and always appends .TMP */
    static std::atomic<unsigned> counter{0};
    ScratchBuffer<wchar_t> buffer;
    for(;;) {
        char id[32];
        std::snprintf(id, sizeof(id), "-%lu-%u", GetCurrentProcessId(), counter++);
        Containers::String path{AllocatedInit, Containers::StringView{join(*directory, ""_s.join({prefix, id, suffix}))}};
        const HANDLE file = CreateFileW(utf8_to_utf16(buffer, path), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if(file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            return withGuard(Utility::move(path));
        }
        /* An earlier process with the same ID may have left the file behind */
        const DWORD error = GetLastError();
        if(error != ERROR_FILE_EXISTS) {
            Error err;
            err << "Path::createTemporaryFile(): can't create" << path << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, error);
            return {Containers::String{}, Containers::ScopeGuard{NoCreate}};
        }
    }

    #else
    #error
    #endif
}

Containers::Optional<Containers::Array<Containers::String>> list(const Containers::StringView path, ListFlags flags) {
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN) || (defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT))
    /* POSIX-compliant Unix, Emscripten */
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    DIR* directory = opendir(Containers::String::nullTerminatedView(path).data());
    if(!directory) {
        Error err;
        err << "Path::list(): can't list" << path << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    Containers::Array<Containers::String> list;

    ScratchBuffer<char> buffer;
    dirent* entry;
    /* readdir() should fail only if the directory pointer is invalid, which
       we already checked above -- so the error handling is done oly for stat()
       below */
    // XXX BUG: a readdir() error looks like the end of the directory, so a partial list is returned. - Claude
    while((entry = readdir(directory)) != nullptr) {
        if((flags >= ListFlag::SkipDirectories) && entry->d_type == DT_DIR)
            continue;
        #ifndef CORRADE_TARGET_EMSCRIPTEN
        if((flags >= ListFlag::SkipFiles) && entry->d_type == DT_REG)
            continue;
        if((flags >= ListFlag::SkipSpecial) && entry->d_type != DT_DIR && entry->d_type != DT_REG && entry->d_type != DT_LNK && entry->d_type != DT_UNKNOWN)
            continue;
        #else
        /* Emscripten doesn't set DT_REG for files, so we treat everything
           that's not a DT_DIR as a file. SkipSpecial has no effect here. */
        if(flags >= ListFlag::SkipFiles && entry->d_type != DT_DIR)
            continue;
        #endif

        /* For symlinks and DT_UNKNOWN we have to ask stat() for the type. If
           that fails for whatever reason, we leave the file in the list -- it
           can be thought of as "neither a file nor directory" and we're told
           to skip files/directories, not "include only files/directories".

           Also do this only if we're told to skip certain entry types, for a
           plain list this is unnecessary overhead. */
        if((flags & (ListFlag::SkipDirectories|ListFlag::SkipFiles|ListFlag::SkipSpecial)) && (entry->d_type == DT_LNK
            #ifndef CORRADE_TARGET_EMSCRIPTEN
            || entry->d_type == DT_UNKNOWN
            #endif
        )) {
            /* stat() follows the symlink, lstat() doesn't */
            struct stat st;
            /** @todo once we figure out a way to test, handle errors from
                stat() (print warnings), add a to make those fail the whole
                operation instead of carrying on; same in glob() */
            if(stat(join(buffer, {path, entry->d_name}).data(), &st) == 0) {
                if(flags >= ListFlag::SkipDirectories && S_ISDIR(st.st_mode))
                    continue;
                if(flags >= ListFlag::SkipFiles && S_ISREG(st.st_mode))
                    continue;
                if(flags >= ListFlag::SkipSpecial && !S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))
                    continue;
            }
        }

        const Containers::StringView file = entry->d_name;
        if((flags >= ListFlag::SkipDotAndDotDot) && (file == "."_s || file == ".."_s))
            continue;

        arrayAppend(list, file);
    }

    closedir(directory);

    /* Windows (not Store/Phone) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    WIN32_FIND_DATAW data;
    ScratchBuffer<wchar_t> buffer;
    HANDLE hFile = FindFirstFileW(utf8_to_utf16(buffer, join(path, "*"_s)), &data);
    if(hFile == INVALID_HANDLE_VALUE) {
        Error err;
        err << "Path::list(): can't list" << path << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }
    Containers::ScopeGuard closeHandle{hFile, FindClose};

    Containers::Array<Containers::String> list;
    ScratchBuffer<char> fileBuffer;

    /* FindFirstFileW() already put the first entry into `data`. It's usually
       `.`, but drive roots have no dot entries, so it can be a regular file. */
    do {
        if((flags >= ListFlag::SkipDirectories) && (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        if((flags >= ListFlag::SkipFiles) && !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        /** @todo symlink support */
        /** @todo are there any special files in WINAPI? */

        const Containers::StringView file = utf16_to_utf8(fileBuffer, data.cFileName);
        if((flags >= ListFlag::SkipDotAndDotDot) && (file == "."_s || file == ".."_s))
            continue;

        arrayAppend(list, file);
    } while(FindNextFileW(hFile, &data));

    const DWORD error = GetLastError();
    if(error != ERROR_NO_MORE_FILES) {
        Error err;
        err << "Path::list(): can't list" << path << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, error);
        return {};
    }
    #else
    #error
    #endif

    if(flags & (ListFlag::SortAscending|ListFlag::SortDescending))
        std::sort(list.begin(), list.end());
    /* We don't have rbegin() / rend() on Array (would require a custom
       iterator class or a StridedArrayView), so just reverse the result */
    if(flags >= ListFlag::SortDescending && !(flags >= ListFlag::SortAscending))
        std::reverse(list.begin(), list.end());

    /* GCC 4.8 needs extra help here */
    return Containers::optional(Utility::move(list));

    /* Other not implemented */
    #else
    Error{} << "Path::list(): not implemented on this platform";
    static_cast<void>(path);
    static_cast<void>(flags);
    return {};
    #endif
}

namespace {

/* Used by size() and read(). Returns NullOpt if the file is not seekable
   (as file existence is already checked when opening the FILE*). */
Containers::Optional<std::size_t> size(std::FILE* const f) {
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN) || defined(CORRADE_TARGET_WINDOWS)
    /* If the file is not seekable, return NullOpt. On POSIX this is usually
       -1 when the file is non-seekable: https://stackoverflow.com/q/3238788
       It's undefined behavior on MSVC, tho (but possibly not on MinGW?):
       https://docs.microsoft.com/en-us/cpp/c-runtime-library/reference/lseek-lseeki64 */
    /** @todo find a reliable way on Windows */
    if(
        #ifndef CORRADE_TARGET_WINDOWS
        lseek(fileno(f), 0, SEEK_END) == -1
        #else
        _lseeki64(_fileno(f), 0, SEEK_END) == -1
        #endif
    ) return {};
    #else
    /** @todo implementation for non-seekable platforms elsewhere? */
    #endif

    // XXX BUG: a file that reports size 0 but has content, like /proc/self/cmdline, reads as empty. - Claude
    // XXX BUG: 32-bit builds truncate sizes of 4 GB and more, so read() returns part of the file. - Claude
    std::fseek(f, 0, SEEK_END);
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    const std::size_t size =
        /* 32-bit Android ignores _LARGEFILE_SOURCE and instead makes ftello()
           available always after API level 24 and never before that
           https://android.googlesource.com/platform/bionic/+/master/docs/32-bit-abi.md */
        #if defined(CORRADE_TARGET_ANDROID) && __SIZEOF_POINTER__ == 4 && __ANDROID_API__ < 24
        std::size_t(ftell(f))
        #else
        std::size_t(ftello(f))
        #endif
        ;
    #elif defined(CORRADE_TARGET_WINDOWS)
    const std::size_t size = std::size_t(_ftelli64(f));
    #else
    const std::size_t size = std::size_t(std::ftell(f));
    #endif

    /* Put the file handle back to its original state */
    std::rewind(f);

    return size;
}

}

Containers::Optional<std::size_t> size(const Containers::StringView filename) {
    /* Special case for "Unicode" Windows support */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const f = std::fopen(Containers::String::nullTerminatedView(filename).data(), "rb");
    #else
    ScratchBuffer<wchar_t> buffer;
    std::FILE* const f = _wfopen(utf8_to_utf16(buffer, filename), L"rb");
    #endif
    if(!f) {
        Error err;
        err << "Path::size(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    Containers::ScopeGuard exit{f, std::fclose};

    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    /* Explicitly fail if opening directories for reading on Unix to prevent
       silent errors, see isDirectory(int) for details. On Windows the fopen()
       fails already. */
    if(isDirectory(fileno(f))) {
        Error{} << "Path::size():" << filename << "is a directory";
        return {};
    }
    #endif

    Containers::Optional<std::size_t> size_ = size(f);
    if(!size_)
        Error{} << "Path::size():" << filename << "is not seekable";
    return size_;
}

Containers::Optional<std::int64_t> lastModification(const Containers::StringView filename) {
    /* Unix, Emscripten */
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    /* GCC 4.8 complains about missing initializers if {} is used. The struct
       is initialized by stat() anyway so it's okay to keep it uninitialized */
    struct stat result;
    if(stat(Containers::String::nullTerminatedView(filename).data(), &result) != 0) {
        Error err;
        err << "Path::lastModification(): can't stat" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    /* Linux (and Android) has st_mtim (and st_mtime is a preprocessor alias to
       st_mtim.tv_sec), which offers nanosecond precision (though the actual
       granularity is ~10s of ms). macOS has the same in an (arguably
       nonstandard) st_mtimespec, but HFS+ has only second precision anyway:
       https://developer.apple.com/library/archive/technotes/tn/tn1150.html#HFSPlusDates
       Emscripten defines st_mtime but sets tv_nsec to zero:
       https://github.com/kripken/emscripten/blob/52ff847187ee30fba48d611e64b5d10e2498fe0f/src/library_syscall.js#L66 */
    return
        #ifdef CORRADE_TARGET_APPLE
        std::int64_t(result.st_mtimespec.tv_sec)*1000000000 + std::int64_t(result.st_mtimespec.tv_nsec)
        #elif defined(st_mtime)
        std::int64_t(result.st_mtim.tv_sec)*1000000000 + std::int64_t(result.st_mtim.tv_nsec)
        #else
        std::int64_t(result.st_mtime)*1000000000
        #endif
        ;

    /* Windows (not Store/Phone) */
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* _wstat64() converts the time to local time and back, which can put it
       hours off. Directories can be opened only with backup semantics. */
    ScratchBuffer<wchar_t> buffer;
    const HANDLE file = CreateFileW(utf8_to_utf16(buffer, filename),
        FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    FILETIME time;
    const bool success = file != INVALID_HANDLE_VALUE && GetFileTime(file, nullptr, nullptr, &time);
    const DWORD error = GetLastError();
    if(file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    if(!success) {
        Error err;
        err << "Path::lastModification(): can't stat" << filename << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, error);
        return {};
    }

    /* FILETIME counts 100 ns intervals since 1601-01-01 UTC, which is
       11644473600 seconds before the Unix epoch */
    return (std::int64_t(std::uint64_t(time.dwHighDateTime) << 32 | time.dwLowDateTime) - 116444736000000000)*100;

    /* Other not implemented */
    #else
    Error{} << "Path::lastModification(): not implemented on this platform";
    static_cast<void>(filename);
    return {};
    #endif
}

namespace {

/* The extra is set to 0 by read() and to 1 by readString(), to use for a null
   terminator */
Containers::Optional<Containers::Array<char>> readInternal(const Containers::StringView filename, std::size_t extra) {
    /* Special case for "Unicode" Windows support */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const f = std::fopen(Containers::String::nullTerminatedView(filename).data(), "rb");
    #else
    ScratchBuffer<wchar_t> buffer;
    std::FILE* const f = _wfopen(utf8_to_utf16(buffer, filename), L"rb");
    #endif
    if(!f) {
        Error err;
        err << "Path::read(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    Containers::ScopeGuard exit{f, std::fclose};

    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    /* Explicitly fail if opening directories for reading on Unix to prevent
       allocation failures or silent errors, see isDirectory(int) for details.
       On Windows the fopen() fails already. */
    if(isDirectory(fileno(f))) {
        Error{} << "Path::read():" << filename << "is a directory";
        return {};
    }
    #endif

    Containers::Optional<std::size_t> size_ = size(f);

    /* If the file is not seekable, read it in chunks. Read directly into the
       output array --- each time add uninitialized 4 kB at the end, pass that
       view to fread(), and then strip away what didn't get filled. Hey, do you
       like the growable array API as much as I do? :D */
    /** @todo that the loop works is only verifiable by setting the condition
        to if(true) and setting chunkSize to 1 -- I don't know about any large
        non-seekable file that could be used for this */
    if(!size_) {
        Containers::Array<char> out;
        constexpr std::size_t chunkSize = 4096;

        std::size_t count;
        do {
            count = std::fread(arrayAppend(out, NoInit, chunkSize + extra).data(), 1, chunkSize, f);
            arrayRemoveSuffix(out, chunkSize + extra - count);
        } while(count);

        if(std::ferror(f)) {
            const int error = errno;
            Error err;
            err << "Path::read(): can't read from" << filename << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, error);
            return {};
        }

        /* GCC 4.8 needs extra help here */
        return Containers::optional(Utility::move(out));
    }

    /* Some special files report more bytes than they actually have (such as
       stuff in /sys). Clamp the returned array to what was reported. */
    Containers::Array<char> out{NoInit, *size_ + extra};
    const std::size_t realSize = std::fread(out.data(), 1, *size_, f);
    CORRADE_INTERNAL_ASSERT(realSize <= *size_);
    if(std::ferror(f)) {
        const int error = errno;
        Error err;
        err << "Path::read(): can't read from" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, error);
        return {};
    }

    return Containers::Array<char>{out.release(), realSize};
}

}

Containers::Optional<Containers::Array<char>> read(const Containers::StringView filename) {
    return readInternal(filename, 0);
}

namespace {

/* Returns true when the whole file was read, otherwise sets errno */
bool readInternal(ScratchBuffer<char>& buffer, std::FILE* const f) {
    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    if(isDirectory(fileno(f))) {
        errno = EISDIR;
        return false;
    }
    #endif

    /* A ScratchBuffer doubles its capacity to grow and can't reach 4 GB, so
       only sizes below 2 GB always fit */
    constexpr std::size_t maxSize = 0x7fffffff;
    /* Files that aren't seekable are read in chunks until a short read */
    const Containers::Optional<std::size_t> fileSize = size(f);
    const std::size_t chunkSize = fileSize ? *fileSize : 4096;

    std::size_t count;
    do {
        const unsigned offset = buffer.size();
        if(chunkSize > maxSize - offset) {
            errno = EFBIG;
            return false;
        }
        buffer.resize(NoInit, offset + unsigned(chunkSize));
        count = std::fread(buffer.data() + offset, 1, chunkSize, f);
        if(std::ferror(f))
            return false;
        buffer.resize(NoInit, offset + unsigned(count));
    } while(!fileSize && count == chunkSize);

    return true;
}

}

bool read(ScratchBuffer<char>& buffer, const Containers::StringView filename) {
    buffer.clear();

    /* Special case for "Unicode" Windows support */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const f = std::fopen(Containers::String::nullTerminatedView(filename).data(), "rb");
    #else
    ScratchBuffer<wchar_t> wideFilename;
    std::FILE* const f = _wfopen(utf8_to_utf16(wideFilename, filename), L"rb");
    #endif
    if(!f)
        return false;

    const bool success = readInternal(buffer, f);
    const int error = errno;
    std::fclose(f);
    if(!success) {
        buffer.clear();
        errno = error;
    }
    return success;
}

Containers::Optional<Containers::String> readString(const Containers::StringView filename) {
    if(Containers::Optional<Containers::Array<char>> data = readInternal(filename, 1)) {
        const std::size_t size = data->size();
        const auto deleter = data->deleter();

        /* If the array is growable because we have read a non-seekable file
           and ASan is active, touching anything after the size will trigger an
           ASan report because we marked the area between size and capacity as
           untouchable "container overflow". However, touching the null
           terminator is generally desirable so it shouldn't cause ASan
           failures. Thus we first resize it to include the null terminator,
           which will update ASan container annotations. */
        if(arrayIsGrowable(*data))
            arrayResize(*data, NoInit, size + 1);

        /* Now it's safe to set the null terminator. In case the array is not
           growable, the allocation doesn't have any ASan annotations, so it's
           fine. However, Array's operator[]() has a debug assert checking for
           the size as well so we need to access the raw memory instead. */
        (*data).data()[size] = '\0';

        /* For the returned String we'll always use the original size,
           excluding ignoring the size change from arrayResize(). */
        return Containers::String{data->release(), size, deleter};
    }

    return {};
}

bool write(const Containers::StringView filename, const Containers::ArrayView<const void> data) {
    /* Special case for "Unicode" Windows support */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const f = std::fopen(Containers::String::nullTerminatedView(filename).data(), "wb");
    #else
    ScratchBuffer<wchar_t> buffer;
    std::FILE* const f = _wfopen(utf8_to_utf16(buffer, filename), L"wb");
    #endif
    if(!f) {
        Error err;
        err << "Path::write(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    Containers::ScopeGuard exit{f, std::fclose};

    if(std::fwrite(data.data(), 1, data.size(), f) != data.size()) {
        const int error = errno;
        Error err;
        err << "Path::write(): can't write to" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, error);
        return false;
    }

    /* fclose() writes what's still buffered, so it can fail too */
    exit.release();
    if(std::fclose(f) != 0) {
        const int error = errno;
        Error err;
        err << "Path::write(): can't write to" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, error);
        return false;
    }

    return true;
}

bool append(const Containers::StringView filename, const Containers::ArrayView<const void> data) {
    /* Special case for "Unicode" Windows support */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const f = std::fopen(Containers::String::nullTerminatedView(filename).data(), "ab");
    #else
    ScratchBuffer<wchar_t> buffer;
    std::FILE* const f = _wfopen(utf8_to_utf16(buffer, filename), L"ab");
    #endif
    if(!f) {
        Error err;
        err << "Path::append(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    Containers::ScopeGuard exit{f, std::fclose};

    if(std::fwrite(data.data(), 1, data.size(), f) != data.size()) {
        const int error = errno;
        Error err;
        err << "Path::append(): can't write to" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, error);
        return false;
    }

    /* Same as in write() above */
    exit.release();
    if(std::fclose(f) != 0) {
        const int error = errno;
        Error err;
        err << "Path::append(): can't write to" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, error);
        return false;
    }

    return true;
}

bool copy(const Containers::StringView from, const Containers::StringView to) {
    /* Special case for "Unicode" Windows support */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const in = std::fopen(Containers::String::nullTerminatedView(from).data(), "rb");
    #else
    ScratchBuffer<wchar_t> pathBuffer;
    std::FILE* const in = _wfopen(utf8_to_utf16(pathBuffer, from), L"rb");
    #endif
    if(!in) {
        Error err;
        err << "Path::copy(): can't open" << from << "for reading:";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    Containers::ScopeGuard exitIn{in, std::fclose};

    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    /* Explicitly fail if opening directories for reading on Unix to prevent
       silent errors, see isDirectory(int) for details. On Windows the fopen()
       fails already. */
    if(isDirectory(fileno(in))) {
        Error{} << "Path::copy(): can't read from" << from << "which is a directory";
        return {};
    }
    #endif

    /* Opening with "wb" would truncate right away, losing the contents if both
       paths point to the same file */
    #ifndef CORRADE_TARGET_WINDOWS
    std::FILE* const out = std::fopen(Containers::String::nullTerminatedView(to).data(), "ab");
    #else
    std::FILE* const out = _wfopen(utf8_to_utf16(pathBuffer, to), L"ab");
    #endif
    if(!out) {
        Error err;
        err << "Path::copy(): can't open" << to << "for writing:";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    Containers::ScopeGuard exitOut{out, std::fclose};

    #if defined(CORRADE_TARGET_UNIX) || defined(CORRADE_TARGET_EMSCRIPTEN)
    struct stat inStat, outStat;
    const bool isSameFile = fstat(fileno(in), &inStat) == 0 &&
        fstat(fileno(out), &outStat) == 0 &&
        S_ISREG(inStat.st_mode) &&
        inStat.st_dev == outStat.st_dev &&
        inStat.st_ino == outStat.st_ino;
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* The CRT fstat() doesn't fill st_ino */
    BY_HANDLE_FILE_INFORMATION inInfo, outInfo;
    const bool isSameFile = GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(in))), &inInfo) &&
        GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(out))), &outInfo) &&
        inInfo.dwVolumeSerialNumber == outInfo.dwVolumeSerialNumber &&
        inInfo.nFileIndexHigh == outInfo.nFileIndexHigh &&
        inInfo.nFileIndexLow == outInfo.nFileIndexLow &&
        /* The 64-bit index isn't guaranteed to be unique on ReFS */
        CompareFileTime(&inInfo.ftCreationTime, &outInfo.ftCreationTime) == 0;
    #else
    const bool isSameFile = false;
    #endif
    if(isSameFile) {
        Utility::Warning{} << "Path::copy():" << from << "and" << to << "are the same file, nothing to do";
        return true;
    }

    /* Devices and pipes can't be truncated, which is reported as EINVAL */
    #ifndef CORRADE_TARGET_WINDOWS
    if(ftruncate(fileno(out), 0) != 0 && errno != EINVAL)
    #else
    if(_chsize_s(_fileno(out), 0) != 0 && errno != EINVAL)
    #endif
    {
        Error err;
        err << "Path::copy(): can't truncate" << to << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return false;
    }

    #if defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200112L
    /* As noted in https://eklitzke.org/efficient-file-copying-on-linux, might
       make the file reading faster. Didn't make any difference in the 100 MB
       benchmark on my ultra-fast SSD, though. */
    posix_fadvise(fileno(in), 0, 0, POSIX_FADV_SEQUENTIAL);
    #endif

    /* 128 kB: https://eklitzke.org/efficient-file-copying-on-linux. The 100 MB
       benchmark agrees, going below is significantly slower and going above is
       not any faster.

       In Emscripten 3.1.27, the stack size was reduced from 5 MB (!) to 64 kB:
        https://github.com/emscripten-core/emscripten/pull/18191
       Which means calling this function with a 128 kB buffer would blow up in
       strange ways. As file copying on the virtual filesystem makes little
       sense, there's no need to optimize for speed, but rather for stability.
       So the stack is just 8 kB there. Oh and OF COURSE even though the stack
       size is hardcoded, there is NO WAY to query the value. Typical. */
    /** @todo investigate if alignas(32) would make any practical difference
        on any system (on glibc, fwrite() calls into mempcpy_avx_unaligned
        always, regardless of the alignment) */
    #if defined(CORRADE_TARGET_EMSCRIPTEN) && __EMSCRIPTEN_MAJOR__*10000 + __EMSCRIPTEN_MINOR__*100 + __EMSCRIPTEN_TINY__ >= 30127
    char buffer[8*1024];
    #else
    char buffer[128*1024];
    #endif
    std::size_t count;
    do {
        count = std::fread(buffer, 1, Containers::arraySize(buffer), in);
        if(std::ferror(in)) {
            const int error = errno;
            Error err;
            err << "Path::copy(): can't read from" << from << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, error);
            return false;
        }
        if(std::fwrite(buffer, 1, count, out) != count) {
            const int error = errno;
            Error err;
            err << "Path::copy(): can't write to" << to << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, error);
            return false;
        }
    } while(count);

    /* Same as in write() above */
    exitOut.release();
    if(std::fclose(out) != 0) {
        const int error = errno;
        Error err;
        err << "Path::copy(): can't write to" << to << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, error);
        return false;
    }

    return true;
}

#if defined(CORRADE_TARGET_UNIX) || (defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT))
void MapDeleter::operator()(const char* const data, const std::size_t size) {
    #ifdef CORRADE_TARGET_UNIX
    if(data && munmap(const_cast<char*>(data), size) == -1)
        Error{} << "Path: can't unmap memory-mapped file";
    // XXX BUG: 0 is a valid descriptor, so a file opened while stdin is closed is never closed. - Claude
    if(_fd)
        close(_fd);
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    if(data)
        UnmapViewOfFile(data);
    if(_hMap)
        CloseHandle(_hMap);
    if(_hFile)
        CloseHandle(_hFile);
    static_cast<void>(size);
    #endif
}

Containers::Optional<Containers::Array<char, MapDeleter>> map(const Containers::StringView filename) {
    #ifdef CORRADE_TARGET_UNIX
    /* Open the file for reading */
    const int fd = open(Containers::String::nullTerminatedView(filename).data(), O_RDWR);
    if(fd == -1) {
        Error err;
        err << "Path::map(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }
    Containers::ScopeGuard closeFd{fd, close};

    /* Get file size */
    // XXX BUG: if lseek() fails here or in mapRead(), mmap() gets SIZE_MAX and reports the wrong error. - Claude
    const off_t currentPos = lseek(fd, 0, SEEK_CUR);
    const std::size_t size = std::size_t(lseek(fd, 0, SEEK_END));
    lseek(fd, currentPos, SEEK_SET);

    /* Map the file. Can't call mmap() with a zero size, so if the file is
       empty just set the pointer to null -- but for consistency keep the fd
       open and let it be handled by the deleter. Array guarantees that deleter
       gets called even in case of a null data. */
    char* data;
    if(!size)
        data = nullptr;
    else if((data = reinterpret_cast<char*>(mmap(nullptr, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0))) == MAP_FAILED) {
        Error err;
        err << "Path::map(): can't map" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    closeFd.release();
    return Containers::Array<char, MapDeleter>{data, size, MapDeleter{fd}};
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* Open the file for writing. Create if it doesn't exist, truncate it if it
       does. */
    ScratchBuffer<wchar_t> buffer;
    HANDLE hFile = CreateFileW(utf8_to_utf16(buffer, filename),
        GENERIC_READ|GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if(hFile == INVALID_HANDLE_VALUE) {
        Error err;
        err << "Path::map(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }
    Containers::ScopeGuard closeHFile{hFile, CloseHandle};

    /* Get file size. GetFileSize() would return only the low 32 bits, with
       0xffffffff doubling as the error value. */
    LARGE_INTEGER fileSize;
    if(!GetFileSizeEx(hFile, &fileSize)) {
        Error err;
        err << "Path::map(): can't get size of" << filename << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }
    const std::size_t size = std::size_t(fileSize.QuadPart);

    /* Can't call CreateFileMapping() with a zero size, so if the file is empty
       just set the pointer to null -- but for consistency keep the handle open
       and let it be handled by the deleter. Array guarantees that deleter gets
       called even in case of a null data. */
    HANDLE hMap;
    char* data;
    Containers::ScopeGuard closeHMap{NoCreate};
    if(!size) {
        hMap = {};
        data = nullptr;
    } else {
        /* Create the file mapping */
        if(!(hMap = CreateFileMappingW(hFile, nullptr, PAGE_READWRITE, 0, 0, nullptr))) {
            Error err;
            err << "Path::map(): can't create file mapping for" << filename << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return {};
        }
        closeHMap = Containers::ScopeGuard{hMap, CloseHandle};

        /* Map the file */
        if(!(data = reinterpret_cast<char*>(MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, 0)))) {
            Error err;
            err << "Path::map(): can't map" << filename << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return {};
        }
    }

    closeHFile.release();
    closeHMap.release();
    return Containers::Array<char, MapDeleter>{data, size, MapDeleter{hFile, hMap}};
    #endif
}

Containers::Optional<Containers::Array<const char, MapDeleter>> mapRead(const Containers::StringView filename) {
    #ifdef CORRADE_TARGET_UNIX
    /* Open the file for reading */
    const int fd = open(Containers::String::nullTerminatedView(filename).data(), O_RDONLY);
    if(fd == -1) {
        Error err;
        err << "Path::mapRead(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }
    Containers::ScopeGuard closeFd{fd, close};

    /* Explicitly fail if opening directories for reading on Unix to prevent
       silent errors, see isDirectory(int) for details */
    if(isDirectory(fd)) {
        Error{} << "Path::mapRead():" << filename << "is a directory";
        return {};
    }

    /* Get file size */
    const off_t currentPos = lseek(fd, 0, SEEK_CUR);
    const std::size_t size = std::size_t(lseek(fd, 0, SEEK_END));
    lseek(fd, currentPos, SEEK_SET);

    /* Map the file. Can't call mmap() with a zero size, so if the file is
       empty just set the pointer to null -- but for consistency keep the fd
       open and let it be handled by the deleter. Array guarantees that deleter
       gets called even in case of a null data. */
    const char* data;
    if(!size)
        data = nullptr;
    else if((data = reinterpret_cast<const char*>(mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0))) == MAP_FAILED) {
        Error err;
        err << "Path::mapRead(): can't map" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }

    closeFd.release();
    return Containers::Array<const char, MapDeleter>{data, size, MapDeleter{fd}};
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)
    /* Open the file for reading */
    ScratchBuffer<wchar_t> buffer;
    HANDLE hFile = CreateFileW(utf8_to_utf16(buffer, filename),
        GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if(hFile == INVALID_HANDLE_VALUE) {
        Error err;
        err << "Path::mapRead(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }
    Containers::ScopeGuard closeHFile{hFile, CloseHandle};

    /* Get file size. Same as in map() above, GetFileSize() would truncate. */
    LARGE_INTEGER fileSize;
    if(!GetFileSizeEx(hFile, &fileSize)) {
        Error err;
        err << "Path::mapRead(): can't get size of" << filename << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }
    const std::size_t size = std::size_t(fileSize.QuadPart);

    /* Can't call CreateFileMapping() with a zero size, so if the file is empty
       just set the pointer to null -- but for consistency keep the handle open
       and let it be handled by the deleter. Array guarantees that deleter gets
       called even in case of a null data. */
    HANDLE hMap;
    char* data;
    Containers::ScopeGuard closeHMap{NoCreate};
    if(!size) {
        hMap = {};
        data = nullptr;
    } else {
        /* Create the file mapping */
        if(!(hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr))) {
            Error err;
            err << "Path::mapRead(): can't create file mapping for" << filename << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return {};
        }
        closeHMap = Containers::ScopeGuard{hMap, CloseHandle};

        /* Map the file */
        if(!(data = reinterpret_cast<char*>(MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0)))) {
            Error err;
            err << "Path::mapRead(): can't map" << filename << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return {};
        }
    }

    closeHFile.release();
    closeHMap.release();
    return Containers::Array<const char, MapDeleter>{data, size, MapDeleter{hFile, hMap}};
    #endif
}

Containers::Optional<Containers::Array<char, MapDeleter>> mapWrite(const Containers::StringView filename, const std::size_t size) {
    #ifdef CORRADE_TARGET_UNIX
    /* Open the file for writing. Create if it doesn't exist, truncate it if it
       does. */
    const int fd = open(Containers::String::nullTerminatedView(filename).data(), O_RDWR|O_CREAT|O_TRUNC, mode_t(0600));
    if(fd == -1) {
        Error err;
        err << "Path::mapWrite(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printErrnoErrorString(err, errno);
        return {};
    }
    Containers::ScopeGuard closeFd{fd, close};

    /* Can't seek, write or mmap() with a zero size, so if the file is empty
       just set the pointer to null -- but for consistency keep the fd open and
       let it be handled by the deleter. Array guarantees that deleter gets
       called even in case of a null data. */
    char* data;
    if(!size) {
         data = nullptr;
    } else {
        /* Resize the file to requested size by seeking one byte before */
        if(lseek(fd, off_t(size - 1), SEEK_SET) == -1) {
            Error err;
            err << "Path::mapWrite(): can't seek to resize" << filename << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, errno);
            return {};
        }

        /* And then writing a zero byte on that position */
        if(::write(fd, "", 1) != 1) {
            Error err;
            err << "Path::mapWrite(): can't write to resize" << filename << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, errno);
            return {};
        }

        /* Map the file */
        if((data = reinterpret_cast<char*>(mmap(nullptr, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0))) == MAP_FAILED) {
            Error err;
            err << "Path::mapWrite(): can't map" << filename << Debug::nospace << ":";
            Utility::Implementation::printErrnoErrorString(err, errno);
            return {};
        }
    }

    closeFd.release();
    return Containers::Array<char, MapDeleter>{data, size, MapDeleter{fd}};
    #elif defined(CORRADE_TARGET_WINDOWS) && !defined(CORRADE_TARGET_WINDOWS_RT)    /* Open the file for writing. Create if it doesn't exist, truncate it if it
       does. */
    ScratchBuffer<wchar_t> buffer;
    HANDLE hFile = CreateFileW(utf8_to_utf16(buffer, filename),
        GENERIC_READ|GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, 0, nullptr);
    if(hFile == INVALID_HANDLE_VALUE) {
        Error err;
        err << "Path::mapWrite(): can't open" << filename << Debug::nospace << ":";
        Utility::Implementation::printWindowsErrorString(err, GetLastError());
        return {};
    }
    Containers::ScopeGuard closeHFile{hFile, CloseHandle};

    /* Can't call CreateFileMapping() with a zero size, so if the file is empty
       just set the pointer to null -- but for consistency keep the handle open
       and let it be handled by the deleter. Array guarantees that deleter gets
       called even in case of a null data. */
    HANDLE hMap;
    char* data;
    Containers::ScopeGuard closeHMap{NoCreate};
    if(!size) {
        hMap = {};
        data = nullptr;
    } else {
        /* Create the file mapping, with the size split into the high and low
           32 bits */
        if(!(hMap = CreateFileMappingW(hFile, nullptr, PAGE_READWRITE, DWORD(std::uint64_t(size) >> 32), DWORD(size & 0xffffffff), nullptr))) {
            Error err;
            err << "Path::mapWrite(): can't create file mapping for" << filename << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return {};
        }
        closeHMap = Containers::ScopeGuard{hMap, CloseHandle};

        /* Map the file */
        if(!(data = reinterpret_cast<char*>(MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, 0)))) {
            Error err;
            err << "Path::mapWrite(): can't map" << filename << Debug::nospace << ":";
            Utility::Implementation::printWindowsErrorString(err, GetLastError());
            return {};
        }
    }

    closeHFile.release();
    closeHMap.release();
    return Containers::Array<char, MapDeleter>{data, size, MapDeleter{hFile, hMap}};
    #endif
}
#endif

} // namespace floormat::Path
