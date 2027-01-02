#include "app.hpp"
#include "compat/assert.hpp"
#include "compat/format.inl"
#include "compat/path.hpp"
#include "compat/scratch-buffer.h"
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <initializer_list>
#include <cr/Algorithms.h>
#include <cr/Array.h>
#include <cr/Optional.h>
#include <cr/Pair.h>
#include <cr/ScopeGuard.h>
#include <cr/String.h>
#include <cr/StringIterable.h>
#include <cr/StructuredBindings.h>
#include <mg/Functions.h>
#ifdef _WIN32
#include "compat/utf16.hpp"
#include <cwchar>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace floormat::Test {

namespace {

#ifdef _WIN32
constexpr bool is_windows = true;
#else
constexpr bool is_windows = false;
#endif

using MappedFile = Optional<Array<const char, Path::MapDeleter>>;

constexpr auto file_data = "\xCA\xFE\xBA\xBE\r\n\0\xDE\xAD\xBE\xEF"_s;

const Optional<String> directory_at_startup = Path::currentDirectory();

template<typename T> concept Writable = requires(T&& data) { Path::write("", forward<T>(data)); };
template<typename T> concept Appendable = requires(T&& data) { Path::append("", forward<T>(data)); };
template<typename T> constexpr bool can_write_and_append = Writable<T> && Appendable<T>;
template<typename T> constexpr bool can_write_or_append = Writable<T> || Appendable<T>;

static_assert(can_write_and_append<ArrayView<char>> && can_write_and_append<ArrayView<const char>>);
static_assert(can_write_and_append<StringView> && can_write_and_append<String> && can_write_and_append<Array<char>>);
static_assert(can_write_and_append<decltype(nullptr)>);
static_assert(can_write_and_append<const float(&)[4]> && can_write_and_append<float(&)[4]>);
static_assert(!can_write_or_append<const char*> && !can_write_or_append<char*>);
static_assert(!can_write_or_append<const char(&)[4]> && !can_write_or_append<char(&)[4]>);
static_assert(!can_write_or_append<void*>);

template<typename... Ts> concept Joinable = requires(Ts&&... args) { Path::join(forward<Ts>(args)...); };

static_assert(Joinable<ScratchBuffer<char>&, const StringIterable&> && Joinable<StringView, StringView>);
static_assert(!Joinable<ScratchBuffer<char>&, StringView> && !Joinable<ScratchBuffer<char>&, const String&>);
static_assert(!Joinable<ScratchBuffer<char>&, const char(&)[4]> && !Joinable<ScratchBuffer<char>&, const char*>);

StringView test_dir() { return "test/path"_s; }

String in_test_dir(StringView name) { return Path::join(test_dir(), name); }
String error_for(StringView before, StringView path, StringView after) { return ""_s.join({before, path, after}); }

template<typename F>
void check_fails(F&& fun, StringView expected_error)
{
    String error;
    bool success;
    {
        const Error redirect{&error};
        success = bool(fun());
    }
    fm_assert(!success);
    fm_assert_equal(expected_error, StringView{error}.prefix(Math::min(error.size(), expected_error.size())));
}

void check_read(ScratchBuffer<char>& buffer, StringView path, StringView expected)
{
    fm_assert(Path::read(buffer, path));
    fm_assert_equal(expected, StringView{buffer});
}

void check_read_fails(StringView path, int expected_errno)
{
    ScratchBuffer<char> buffer;
    buffer.push_back('x');
    String printed;
    bool success;
    int error;
    {
        const Error redirect{&printed};
        errno = 0;
        success = Path::read(buffer, path);
        error = errno;
    }
    fm_assert(!success);
    fm_assert_equal(expected_errno, error);
    fm_assert(printed.isEmpty());
    fm_assert(buffer.empty());
}

void remove_if_exists(StringView path)
{
    if (Path::exists(path))
        fm_assert(Path::remove(path));
    fm_assert(!Path::exists(path));
}

void check_file(StringView path, StringView expected)
{
    const auto contents = Path::readString(path);
    fm_assert(contents);
    fm_assert_equal(expected, StringView{*contents});
}

void check_list(StringView path, Path::ListFlags flags, std::initializer_list<StringView> expected)
{
    const auto list = Path::list(path, flags);
    fm_assert(list);
    fm_assert_equal(expected.size(), list->size());
    size_t i = 0;
    for (const StringView name : expected)
        fm_assert_equal(name, StringView{(*list)[i++]});
}

void check_system_path(const Optional<String>& path)
{
    fm_assert(path);
    fm_assert(!path->isEmpty());
    fm_assert(!path->contains('\0'));
    fm_assert(*path->end() == '\0');
    if constexpr(is_windows)
        fm_assert(!path->contains('\\'));
}

void make_fixtures()
{
    for (const auto name : { "dir"_s, "šňůra"_s, "list/dir"_s, "list-ůtf8/šňůra"_s, "list-empty"_s })
        fm_assert(Path::make(in_test_dir(name)));
    for (const auto name : { "file"_s, "hýždě"_s, "list/file"_s, "list-ůtf8/hýždě"_s })
        fm_assert(Path::write(in_test_dir(name), file_data));
    fm_assert(Path::write(in_test_dir("empty"_s), nullptr));
}

#ifdef _WIN32
// Reads and writes through any other handle fail while the file is locked.
class FileLock final
{
    HANDLE handle;

public:
    explicit FileLock(StringView path)
    {
        ScratchBuffer<wchar_t> buffer;
        handle = CreateFileW(utf8_to_utf16(buffer, path), GENERIC_READ|GENERIC_WRITE,
                             FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        fm_assert(handle != INVALID_HANDLE_VALUE);
        OVERLAPPED overlapped{};
        fm_assert(LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,
                             0, MAXDWORD, MAXDWORD, &overlapped));
    }

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    ~FileLock() noexcept { CloseHandle(handle); }
};
#endif

void set_current_directory(StringView path)
{
#ifdef _WIN32
    ScratchBuffer<wchar_t> buffer;
    fm_assert(SetCurrentDirectoryW(utf8_to_utf16(buffer, path)));
#else
    fm_assert(::chdir(String::nullTerminatedView(path).data()) == 0);
#endif
}

class EnvironmentVariable final
{
    const char* name;
    Optional<String> previous;

    static void set(const char* name, const char* value)
    {
#ifdef _WIN32
        fm_assert(_putenv_s(name, value ? value : "") == 0);
#else
        fm_assert((value ? setenv(name, value, 1) : unsetenv(name)) == 0);
#endif
    }

public:
    explicit EnvironmentVariable(const char* name, const char* value) : name{name}
    {
        if (const char* const s = std::getenv(name))
            previous = String{s};
        set(name, value);
    }

    EnvironmentVariable(const EnvironmentVariable&) = delete;
    EnvironmentVariable& operator=(const EnvironmentVariable&) = delete;
    ~EnvironmentVariable() noexcept { set(name, previous ? previous->data() : nullptr); }
};

#ifdef _WIN32
void test_utf8_to_utf16()
{
    ScratchBuffer<wchar_t> buffer;

    const auto check = [&](StringView text, const wchar_t* expected) {
        fm_assert(utf8_to_utf16(buffer, text) == buffer.data());
        fm_assert_equal(std::wcslen(expected), (size_t)buffer.size());
        fm_assert(std::wcscmp(buffer.data(), expected) == 0);
    };

    check(""_s, L"");
    check("\xc5\xbc\xf0\x9f\x8d\x8c.txt"_s, L"\u017c\U0001f34c.txt");
    check("abcdef"_s.prefix(3), L"abc");
    check("\xff\xff"_s, L"\ufffd\ufffd");
    check(""_s, L"");
}

void test_utf16_to_utf8()
{
    ScratchBuffer<char> buffer;

    const auto check = [&](const auto& text, StringView expected) {
        const StringView actual = utf16_to_utf8(buffer, text);
        fm_assert_equal(expected, actual);
        fm_assert(actual.data() == buffer.data());
        fm_assert_equal((size_t)buffer.size(), actual.size());
        fm_assert(actual.flags() >= StringViewFlag::NullTerminated);
        fm_assert(buffer.data()[buffer.size()] == 0);
    };

    check(L"", ""_s);
    check(L"\u017c\U0001f34c.txt", "\xc5\xbc\xf0\x9f\x8d\x8c.txt"_s);
    check(L"\u4e2d\u6587", "\xe4\xb8\xad\xe6\x96\x87"_s);
    check(L"a\xd83c", "a\xef\xbf\xbd"_s);
    check(ArrayView<const wchar_t>{L"abcdef", 3}, "abc"_s);
    const wchar_t padded[8] = L"abc";
    check(padded, "abc"_s);
    check(ArrayView<const wchar_t>{}, ""_s);
}
#endif

void test_native_separators()
{
    const String native = Path::toNativeSeparators("this\\is a weird/system\\right"_s);
    fm_assert_equal(is_windows ? "this\\is a weird\\system\\right"_s : "this\\is a weird/system\\right"_s,
                    StringView{native});

    const String portable = Path::fromNativeSeparators("put\\ that/somewhere\\ else"_s);
    fm_assert_equal(is_windows ? "put/ that/somewhere/ else"_s : "put\\ that/somewhere\\ else"_s,
                    StringView{portable});

    // Windows converts no slash after \\?\, so the path would be a different one.
    const String extended = Path::fromNativeSeparators("\\\\?\\C:\\put\\that"_s);
    fm_assert_equal("\\\\?\\C:\\put\\that"_s, StringView{extended});

    String input{AllocatedInit, "foo\\bar/"_s};
    const char* const data = input.data();
#ifdef _WIN32
    input = Path::fromNativeSeparators(move(input));
    fm_assert_equal("foo/bar/"_s, StringView{input});
    fm_assert(input.data() == data);
    input = Path::toNativeSeparators(move(input));
    fm_assert_equal("foo\\bar\\"_s, StringView{input});
    fm_assert(input.data() == data);
#else
    fm_assert(Path::fromNativeSeparators(input).data() == data);
    fm_assert(Path::toNativeSeparators(input).data() == data);
#endif
}

void check_split(StringView path, StringView head, StringView tail)
{
    fm_assert_equal(pair(head, tail), Path::split(path));
    fm_assert_equal(head, Path::path(path));
    fm_assert_equal(tail, Path::filename(path));
}

void test_split_path()
{
    static constexpr struct { StringView path, head, tail; } cases[] = {
        { ""_s,                            ""_s,                   ""_s         },
        { "foo.txt"_s,                     ""_s,                   "foo.txt"_s  },
        { ".config/corrade/"_s,            ".config/corrade"_s,    ""_s         },
        { "foo/bar/map.conf"_s,            "foo/bar"_s,            "map.conf"_s },
        { "/foo/bar/map.conf"_s,           "/foo/bar"_s,           "map.conf"_s },
        { "//computer/foo/bar/map.conf"_s, "//computer/foo/bar"_s, "map.conf"_s },
        { "/root"_s,                       "/"_s,                  "root"_s     },
        { "/"_s,                           "/"_s,                  ""_s         },
        { "//computer"_s,                  "//"_s,                 "computer"_s },
        { "//"_s,                          "//"_s,                 ""_s         },
        { "///foo"_s,                      "///"_s,                "foo"_s      },
        { "//computer/"_s,                 "//computer"_s,         ""_s         },
        { "foo//bar"_s,                    "foo"_s,                "bar"_s      },
        { "/foo//bar"_s,                   "/foo"_s,               "bar"_s      },
        { "foo/bar///"_s,                  "foo/bar"_s,            ""_s         },
    };
    for (const auto& x : cases)
        check_split(x.path, x.head, x.tail);
}

void test_split_windows()
{
    static constexpr struct { StringView path, head, tail, unix_head, unix_tail; } cases[] = {
        { "C:/foo"_s,       "C:/"_s,     "foo"_s, "C:"_s, "foo"_s          },
        { "c:/foo"_s,       "c:/"_s,     "foo"_s, "c:"_s, "foo"_s          },
        { "C:/"_s,          "C:/"_s,     ""_s,    "C:"_s, ""_s             },
        { "C:\\"_s,         "C:\\"_s,    ""_s,    ""_s,   "C:\\"_s         },
        { "C:\\foo\\bar"_s, "C:\\foo"_s, "bar"_s, ""_s,   "C:\\foo\\bar"_s },
        { "C:/foo\\bar"_s,  "C:/foo"_s,  "bar"_s, "C:"_s, "foo\\bar"_s     },
        { "C:foo"_s,        "C:"_s,      "foo"_s, ""_s,   "C:foo"_s        },
        { "C:"_s,           "C:"_s,      ""_s,    ""_s,   "C:"_s           },
        { "foo\\bar"_s,     "foo"_s,     "bar"_s, ""_s,   "foo\\bar"_s     },
        { "\\foo"_s,        "\\"_s,      "foo"_s, ""_s,   "\\foo"_s        },

        { "//server/share"_s,     "//server/share"_s,  ""_s,    "//server"_s,       "share"_s },
        { "//server/share/"_s,    "//server/share/"_s, ""_s,    "//server/share"_s, ""_s      },
        { "//server/share/dir"_s, "//server/share/"_s, "dir"_s, "//server/share"_s, "dir"_s   },
        { "\\\\server\\share\\dir\\x.exe"_s, "\\\\server\\share\\dir"_s, "x.exe"_s,
          ""_s, "\\\\server\\share\\dir\\x.exe"_s },
        { "//server/share//dir//x.exe"_s, "//server/share//dir"_s, "x.exe"_s, "//server/share//dir"_s, "x.exe"_s },

        { "\\\\?\\C:\\foo\\bin"_s, "\\\\?\\C:\\foo"_s,    "bin"_s,     ""_s, "\\\\?\\C:\\foo\\bin"_s },
        { "\\\\?\\C:\\bin"_s,      "\\\\?\\C:\\"_s,       "bin"_s,     ""_s, "\\\\?\\C:\\bin"_s      },
        { "\\\\?\\C:\\"_s,         "\\\\?\\C:\\"_s,       ""_s,        ""_s, "\\\\?\\C:\\"_s         },
        { "\\\\?\\C:"_s,           "\\\\?\\C:"_s,         ""_s,        ""_s, "\\\\?\\C:"_s           },
        { "\\\\?\\C:/foo/bin"_s,   "\\\\?\\C:/foo/bin"_s, ""_s,        "\\\\?\\C:/foo"_s,  "bin"_s   },
        { "\\\\?\\C:\\foo/bin"_s,  "\\\\?\\C:\\"_s,       "foo/bin"_s, "\\\\?\\C:\\foo"_s, "bin"_s   },
        { "\\\\?\\UNC\\server\\share\\dir"_s, "\\\\?\\UNC\\server\\share\\"_s, "dir"_s,
          ""_s, "\\\\?\\UNC\\server\\share\\dir"_s },
        { "\\\\?\\UNC\\server\\share"_s, "\\\\?\\UNC\\server\\share"_s, ""_s,
          ""_s, "\\\\?\\UNC\\server\\share"_s },
        { "\\\\?\\unc\\server\\share\\"_s, "\\\\?\\unc\\server\\share\\"_s, ""_s,
          ""_s, "\\\\?\\unc\\server\\share\\"_s },
        { "\\\\?\\UNC/server/share"_s, "\\\\?\\UNC/server/share"_s, ""_s, "\\\\?\\UNC/server"_s, "share"_s },

        { "//?/C:/foo/bin"_s, "//?/C:/foo"_s, "bin"_s, "//?/C:/foo"_s, "bin"_s },
        { "//?/C:/bin"_s,     "//?/C:/"_s,    "bin"_s, "//?/C:"_s,     "bin"_s },
        { "//?/C:"_s,         "//?/C:"_s,     ""_s,    "//?"_s,        "C:"_s  },
        { "//?/"_s,           "//?/"_s,       ""_s,    "//?"_s,        ""_s    },
        { "//?/foo"_s,        "//?/foo"_s,    ""_s,    "//?"_s,        "foo"_s },
        { "//?/UNC/server/share/dir/x.exe"_s, "//?/UNC/server/share/dir"_s, "x.exe"_s,
          "//?/UNC/server/share/dir"_s, "x.exe"_s },
        { "\\\\.\\C:\\foo\\bin"_s, "\\\\.\\C:\\foo"_s, "bin"_s,  ""_s,         "\\\\.\\C:\\foo\\bin"_s },
        { "\\\\.\\"_s,             "\\\\.\\"_s,        ""_s,     ""_s,         "\\\\.\\"_s             },
        { "//./C:/bin"_s,          "//./C:/"_s,        "bin"_s,  "//./C:"_s,   "bin"_s                 },
        { "//./pipe/name"_s,       "//./pipe/"_s,      "name"_s, "//./pipe"_s, "name"_s                },
        { "//./UNC/server/share"_s, "//./UNC/server/share"_s, ""_s, "//./UNC/server"_s, "share"_s      },
    };
    for (const auto& x : cases)
        if constexpr(is_windows)
            check_split(x.path, x.head, x.tail);
        else
            check_split(x.path, x.unix_head, x.unix_tail);
}

void test_split_flags()
{
    using enum StringViewFlag;
    static constexpr struct { StringView path; StringViewFlags head, tail; } cases[] = {
        { ""_s,                                  Global|NullTerminated, Global|NullTerminated },
        { "/path"_s,                             Global,                Global|NullTerminated },
        { "path/"_s,                             Global,                Global|NullTerminated },
        { "/"_s,                                 Global|NullTerminated, Global|NullTerminated },
        { {"path/file.txt", 13, NullTerminated}, {},                    NullTerminated        },
        { {"path/file.txt!", 13, Global},        Global,                Global                },
    };
    for (const auto& x : cases)
    {
        const auto split = Path::split(x.path);
        fm_assert_equal(x.head, split.first().flags());
        fm_assert_equal(x.tail, split.second().flags());
        fm_assert_equal(x.head, Path::path(x.path).flags());
        fm_assert_equal(x.tail, Path::filename(x.path).flags());
    }
}

void test_split_extension()
{
    static constexpr struct { StringView path, name, extension; } cases[] = {
        { ""_s,                            ""_s,                        ""_s     },
        { "file.txt"_s,                    "file"_s,                    ".txt"_s },
        { "file.tar.gz"_s,                 "file.tar"_s,                ".gz"_s  },
        { "/etc/passwd"_s,                 "/etc/passwd"_s,             ""_s     },
        { "/etc/rc.d/file"_s,              "/etc/rc.d/file"_s,          ""_s     },
        { "/home/no."_s,                   "/home/no"_s,                "."_s    },
        { "/home/mosra/.bashrc"_s,         "/home/mosra/.bashrc"_s,     ""_s     },
        { ".bashrc"_s,                     ".bashrc"_s,                 ""_s     },
        { "/home/mosra/Code/.."_s,         "/home/mosra/Code/.."_s,     ""_s     },
        { ".."_s,                          ".."_s,                      ""_s     },
        { "/home/mosra/."_s,               "/home/mosra/."_s,           ""_s     },
        { "."_s,                           "."_s,                       ""_s     },
        { "... And Justice For All.mp3"_s, "... And Justice For All"_s, ".mp3"_s },
        { "... And Justice For All"_s,     "... And Justice For All"_s, ""_s     },
        { "C:\\rc.d\\file"_s, is_windows ? "C:\\rc.d\\file"_s : "C:\\rc"_s, is_windows ? ""_s : ".d\\file"_s },
        { "C:.bashrc"_s,      is_windows ? "C:.bashrc"_s : "C:"_s,          is_windows ? ""_s : ".bashrc"_s  },
    };
    for (const auto& x : cases)
        fm_assert_equal(pair(x.name, x.extension), Path::splitExtension(x.path));

    using enum StringViewFlag;
    const auto split = Path::splitExtension("file.txt"_s), no_extension = Path::splitExtension("file"_s);
    fm_assert_equal(StringViewFlags{Global}, split.first().flags());
    fm_assert_equal(Global|NullTerminated, split.second().flags());
    fm_assert_equal(Global|NullTerminated, no_extension.first().flags());
    fm_assert_equal(Global|NullTerminated, no_extension.second().flags());
}

void test_join()
{
    static constexpr struct { StringView path, filename, joined, unix_joined; } cases[] = {
        { ""_s,          "/foo.txt"_s,  "/foo.txt"_s,          "/foo.txt"_s          },
        { ""_s,          ""_s,          ""_s,                  ""_s                  },
        { "/foo/bar"_s,  "/file.txt"_s, "/file.txt"_s,         "/file.txt"_s         },
        { "/foo/bar/"_s, "file.txt"_s,  "/foo/bar/file.txt"_s, "/foo/bar/file.txt"_s },
        { "/foo/bar"_s,  "file.txt"_s,  "/foo/bar/file.txt"_s, "/foo/bar/file.txt"_s },

        { "/foo/bar"_s,  "X:/path/file.txt"_s, "X:/path/file.txt"_s,  "/foo/bar/X:/path/file.txt"_s },
        { "D:/cwd"_s,    "C:\\foo\\x.json"_s,  "C:\\foo\\x.json"_s,   "D:/cwd/C:\\foo\\x.json"_s    },
        { "C:/foo"_s,    "C:file.txt"_s,       "C:file.txt"_s,        "C:/foo/C:file.txt"_s         },
        { "D:/foo"_s,    "\\file.txt"_s,       "\\file.txt"_s,        "D:/foo/\\file.txt"_s         },
        { "C:"_s,        "file.txt"_s,         "C:/file.txt"_s,       "C:/file.txt"_s               },
        { "C:\\foo\\"_s, "file.txt"_s,         "C:\\foo\\file.txt"_s, "C:\\foo\\/file.txt"_s        },
        { "D:/foo"_s, "\\\\server\\share\\file.txt"_s,
          "\\\\server\\share\\file.txt"_s, "D:/foo/\\\\server\\share\\file.txt"_s },
        { "D:/foo"_s, "\\\\?\\C:\\file.txt"_s, "\\\\?\\C:\\file.txt"_s, "D:/foo/\\\\?\\C:\\file.txt"_s },
        { "\\\\?\\C:\\foo"_s, "bar/file.txt"_s, "\\\\?\\C:\\foo\\bar\\file.txt"_s, "\\\\?\\C:\\foo/bar/file.txt"_s },
        { "\\\\?\\C:\\"_s, "file.txt"_s, "\\\\?\\C:\\file.txt"_s, "\\\\?\\C:\\/file.txt"_s },
        { "//?/C:/foo"_s, "bar/file.txt"_s, "//?/C:/foo/bar/file.txt"_s, "//?/C:/foo/bar/file.txt"_s },
    };
    ScratchBuffer<char> buffer;
    const auto check = [&buffer](const StringIterable& paths, StringView expected) {
        fm_assert_equal(expected, StringView{Path::join(paths)});
        const StringView joined = Path::join(buffer, paths);
        fm_assert_equal(expected, joined);
        fm_assert(joined.data() == buffer.data() && joined.flags() & StringViewFlag::NullTerminated);
        fm_assert(joined.data()[joined.size()] == '\0');
    };

    for (const auto& x : cases)
    {
        const StringView expected = is_windows ? x.joined : x.unix_joined;
        fm_assert_equal(expected, StringView{Path::join(x.path, x.filename)});
        check({x.path, x.filename}, expected);
    }

    check({"foo"_s, "bar"_s, "file.txt"_s}, "foo/bar/file.txt"_s);
    check({"foo"_s, "/bar"_s, "file.txt"_s}, "/bar/file.txt"_s);
    check({"foo"_s, ""_s, "file.txt"_s}, "foo/file.txt"_s);
    check({""_s, ""_s, "file.txt"_s}, "file.txt"_s);
    check({"foo"_s, "bar"_s, ""_s}, "foo/bar/"_s);
    check({"file.txt"_s}, "file.txt"_s);
    check({}, ""_s);
    check({"\\\\?\\C:\\foo"_s, "a/b"_s, "c/d"_s},
          is_windows ? "\\\\?\\C:\\foo\\a\\b\\c\\d"_s : "\\\\?\\C:\\foo/a/b/c/d"_s);

    const String long_name{DirectInit, 3001, 'x'};
    check({"foo"_s, long_name, "bar"_s}, ""_s.join({"foo/"_s, long_name, "/bar"_s}));
}

void test_exists()
{
    fm_assert(Path::exists(test_dir()));
    fm_assert(Path::exists(in_test_dir("file"_s)));
    fm_assert(Path::exists(in_test_dir("fileX"_s).exceptSuffix(1)));
    fm_assert(Path::exists(in_test_dir("hýždě"_s)));
    fm_assert(!Path::exists(in_test_dir("nonexistent"_s)));
    fm_assert(Path::exists("."_s));
    fm_assert(!Path::exists(""_s));

    fm_assert(Path::isDirectory(in_test_dir("dir"_s)));
    fm_assert(Path::isDirectory(in_test_dir("dirX"_s).exceptSuffix(1)));
    fm_assert(Path::isDirectory(in_test_dir("šňůra"_s)));
    fm_assert(!Path::isDirectory(in_test_dir("file"_s)));
    fm_assert(!Path::isDirectory(in_test_dir("fileX"_s).exceptSuffix(1)));
    fm_assert(!Path::isDirectory(in_test_dir("hýždě"_s)));
    fm_assert(!Path::isDirectory(in_test_dir("nonexistent"_s)));
}

void check_make(StringView path)
{
    remove_if_exists(path);
    fm_assert(Path::make(path));
    fm_assert(Path::isDirectory(path));
    fm_assert(Path::make(path));
}

void test_make()
{
    for (const auto name : { "path/to/new/dir"_s, "path/to/new"_s, "path/to"_s, "path"_s })
        remove_if_exists(in_test_dir(name));
    check_make(in_test_dir("path/to/new/dir"_s));
    check_make(in_test_dir("leaf"_s));
    check_make(in_test_dir("leafX"_s).exceptSuffix(1));
    check_make(in_test_dir("složka"_s));
    fm_assert(Path::make(in_test_dir("leaf///"_s)));
#ifdef _WIN32
    for (const auto name : { "backslash\\to\\dir"_s, "backslash\\to"_s, "backslash"_s })
        remove_if_exists(in_test_dir(name));
    check_make(in_test_dir("backslash\\to\\dir"_s));
#endif

    const auto current = Path::currentDirectory();
    fm_assert(current);
    StringView root = *current;
    while (Path::path(root) != root)
        root = Path::path(root);
    fm_assert(Path::make(root));
    fm_assert(Path::make(""_s));
    fm_assert(Path::make("."_s));
    fm_assert(Path::make(".."_s));

    const String file = in_test_dir("file"_s);
    check_fails([&] { return Path::make(file); },
                error_for("Path::make(): "_s, file, " exists but is not a directory\n"_s));
    check_fails([&] { return Path::make(Path::join(file, "sub/dir"_s)); },
                error_for("Path::make(): can't create "_s, file,
                          is_windows ? "/sub: error 3 ("_s : "/sub: error 20 ("_s));
}

void test_remove()
{
    for (const auto name : { "removed"_s, "smazaný hýždě"_s })
    {
        const String path = in_test_dir(name), longer = path + "X"_s;
        for (const StringView p : { StringView{path}, longer.exceptSuffix(1) })
        {
            fm_assert(Path::write(path, "a"_s));
            fm_assert(Path::exists(path));
            fm_assert(Path::remove(p));
            fm_assert(!Path::exists(path));

            fm_assert(Path::make(path));
            fm_assert(Path::isDirectory(path));
            fm_assert(Path::remove(p));
            fm_assert(!Path::exists(path));
        }
    }

    check_fails([] { return Path::remove("nonexistent"_s); },
                "Path::remove(): can't remove nonexistent: error 2 ("_s);

    const String dir = in_test_dir("list"_s);
    check_fails([&] { return Path::remove(dir); },
                is_windows ? error_for("Path::remove(): can't remove directory "_s, dir, ": error 145 ("_s)
                           : error_for("Path::remove(): can't remove "_s, dir, ": error "_s));
    fm_assert(Path::exists(dir));
}

void test_move()
{
    const auto check_move = [](StringView from, StringView to) {
        fm_assert(Path::move(from, to));
        fm_assert(!Path::exists(from));
        fm_assert(Path::exists(to));
    };

    const String from = in_test_dir("old"_s), to = in_test_dir("new"_s);
    remove_if_exists(from);
    remove_if_exists(to);
    fm_assert(Path::make(from));
    check_move(from, to);
    fm_assert(Path::remove(to));

    fm_assert(Path::write(from, "a"_s));
    check_move(from, to);
    check_file(to, "a"_s);

    fm_assert(Path::write(from, "b"_s));
    check_move((from + "X"_s).exceptSuffix(1), (to + "X"_s).exceptSuffix(1));
    check_file(to, "b"_s);

    check_move(to, in_test_dir("nový hýždě"_s));
    check_move(in_test_dir("nový hýždě"_s), to);
    check_file(to, "b"_s);

    check_fails([&] { return Path::move("nonexistent"_s, to); },
                error_for("Path::move(): can't move nonexistent to "_s, to, ": error 2 ("_s));
}

void test_current_directory()
{
    check_system_path(directory_at_startup);
    fm_assert(Path::isDirectory(*directory_at_startup));

    const auto current = Path::currentDirectory();
    check_system_path(current);
    remove_if_exists("test-path.mark"_s);
    fm_assert(Path::write("test-path.mark"_s, "a"_s));
    fm_assert(Path::exists(Path::join(*current, "test-path.mark"_s)));
    fm_assert(Path::remove("test-path.mark"_s));

    set_current_directory(in_test_dir("šňůra"_s));
    const auto utf8 = Path::currentDirectory();
    set_current_directory(*current);
    check_system_path(utf8);
    fm_assert_equal("šňůra"_s, Path::filename(*utf8));

#ifdef _WIN32
    fm_assert(!current->hasPrefix("\\\\?\\"_s));
    const String extended = "\\\\?\\"_s + Path::toNativeSeparators(*current);
    set_current_directory(extended);
    const auto actual = Path::currentDirectory();
    set_current_directory(*current);
    fm_assert(actual);
    fm_assert_equal(StringView{extended}, StringView{*actual});
#else
    const String removed = Path::join(*current, in_test_dir("removed-directory"_s));
    fm_assert(Path::make(removed));
    set_current_directory(removed);
    fm_assert(Path::remove(removed));
    check_fails([] { return Path::currentDirectory(); }, "Path::currentDirectory(): error 2 ("_s);
    set_current_directory(*current);
#endif

    const auto restored = Path::currentDirectory();
    fm_assert(restored);
    fm_assert_equal(StringView{*current}, StringView{*restored});
}

void test_library_location()
{
    const auto executable = Path::executableLocation();
    check_system_path(executable);
    fm_assert(Path::exists(*executable));
    fm_assert(!Path::isDirectory(*executable));

    const auto library = Path::libraryLocation(&test_path);
    check_system_path(library);
    fm_assert_equal(Path::filename(*executable), Path::filename(*library));
    const auto from_pointer = Path::libraryLocation(reinterpret_cast<const void*>(&test_path));
    check_system_path(from_pointer);
    fm_assert_equal(StringView{*library}, StringView{*from_pointer});

    constexpr auto error = "Path::libraryLocation(): can't get library location"_s;
    check_fails([] { return Path::libraryLocation(nullptr); },
                error + (is_windows ? ": error 87 ("_s : "\n"_s));
    check_fails([] { return Path::libraryLocation(reinterpret_cast<const void*>(0xbadcafe)); },
                error + (is_windows ? ": error 126 ("_s : "\n"_s));
}

void test_system_directories()
{
#ifdef _WIN32
    check_system_path(Path::homeDirectory());
    fm_assert(Path::homeDirectory() == Path::fromNativeSeparators(std::getenv("USERPROFILE")));
    const auto configuration = Path::configurationDirectory("Floormat Tést"_s);
    check_system_path(configuration);
    fm_assert(Path::isDirectory(Path::path(*configuration)));
    fm_assert_equal("Floormat Tést"_s, Path::filename(*configuration));
    {
        const EnvironmentVariable tmp{"TMP", "C:\\"};
        const auto temporary = Path::temporaryDirectory();
        check_system_path(temporary);
        fm_assert_equal("C:/"_s, StringView{*temporary});
    }
#else
    {
        const EnvironmentVariable home{"HOME", "/home/hýždě"}, config{"XDG_CONFIG_HOME", nullptr};
        fm_assert(Path::homeDirectory() == "/home/hýždě"_s);
#ifndef __APPLE__
        fm_assert(Path::configurationDirectory("Floormat"_s) == "/home/hýždě/.config/floormat"_s);
        for (const char* const value : { "", "config" })
        {
            const EnvironmentVariable ignored_config{"XDG_CONFIG_HOME", value};
            fm_assert(Path::configurationDirectory("Floormat"_s) == "/home/hýždě/.config/floormat"_s);
        }
        const EnvironmentVariable other_config{"XDG_CONFIG_HOME", "/config"};
        fm_assert(Path::configurationDirectory("Floormat"_s) == "/config/floormat"_s);
#endif
    }

    // A container may run under a user without an entry in the password database.
    const passwd* const user = ::getpwuid(::getuid());
    const String user_home{user ? user->pw_dir : ""};
    for (const char* const no_home : { (const char*)nullptr, "", "home" })
    {
        const EnvironmentVariable home{"HOME", no_home}, config{"XDG_CONFIG_HOME", nullptr};
        if (user_home.hasPrefix('/'))
        {
#ifdef __APPLE__
            const String expected = Path::join({user_home, "Library/Application Support"_s, "Floormat"_s});
#else
            const String expected = Path::join({user_home, ".config"_s, "floormat"_s});
#endif
            fm_assert(Path::homeDirectory() == user_home);
            fm_assert(Path::configurationDirectory("Floormat"_s) == expected);
        }
        else
        {
            check_fails([] { return Path::homeDirectory(); }, "Path::homeDirectory(): neither $HOME nor "_s);
            check_fails([] { return Path::configurationDirectory("Floormat"_s); },
                        "Path::configurationDirectory(): neither $"_s);
        }
    }
#endif

    const auto temporary = Path::temporaryDirectory();
    check_system_path(temporary);
    fm_assert(Path::isDirectory(*temporary));
}

void test_create_temporary_file()
{
    const auto dir = Path::temporaryDirectory();
    fm_assert(dir);
    String names[2];
    {
        const auto [filename1, _] = Path::createTemporaryFile("test-path hýždě"_s, ".dat"_s);
        const auto [filename2, _] = Path::createTemporaryFile("test-path hýždě"_s, ".dat"_s);
        fm_assert(filename1 != filename2);
        names[0] = filename1;
        names[1] = filename2;
        for (const String& name : names)
        {
            check_file(name, ""_s);
            fm_assert_equal(StringView{*dir}, Path::path(name));
            fm_assert(Path::filename(name).hasPrefix("test-path hýždě-"_s));
            fm_assert(name.hasSuffix(".dat"_s));
        }
        fm_assert(Path::write(filename1, "a"_s));
        check_file(filename1, "a"_s);
        check_file(filename2, ""_s);
    }
    for (const String& name : names)
        fm_assert(!Path::exists(name));

    // Moving a String this short moves its characters too, unless it's allocated.
    String name;
    {
        auto file = Path::createTemporaryFile("a"_s, {});
        const auto [filename, _] = move(file);
        name = filename;
        fm_assert(Path::exists(name));
    }
    fm_assert(!Path::exists(name));

    const auto create_file = [] {
        const auto [filename, _] = Path::createTemporaryFile("nonexistent/a"_s, {});
        return bool(filename);
    };
    check_fails(create_file,
                error_for("Path::createTemporaryFile(): can't create "_s, *dir, "/nonexistent/a-"_s));
}

void test_list()
{
    using enum Path::ListFlag;
    const String dir = in_test_dir("list"_s);
    const auto unsorted = Path::list(dir);
    fm_assert(unsorted);
    fm_assert_equal(size_t{4}, unsorted->size());

    check_list(dir, SortAscending, { "."_s, ".."_s, "dir"_s, "file"_s });
    check_list(dir, SortDescending, { "file"_s, "dir"_s, ".."_s, "."_s });
    check_list(dir, SortAscending|SortDescending, { "."_s, ".."_s, "dir"_s, "file"_s });
    check_list(dir, SortAscending|SkipDirectories, { "file"_s });
    check_list(dir, SortAscending|SkipFiles, { "."_s, ".."_s, "dir"_s });
    check_list(dir, SortAscending|SkipSpecial, { "."_s, ".."_s, "dir"_s, "file"_s });
    check_list(dir, SortAscending|SkipDotAndDotDot, { "dir"_s, "file"_s });
    check_list(dir, SkipFiles|SkipDirectories, {});
    check_list((dir + "X"_s).exceptSuffix(1), SortAscending, { "."_s, ".."_s, "dir"_s, "file"_s });
    check_list(dir + "/"_s, SortAscending, { "."_s, ".."_s, "dir"_s, "file"_s });
    check_list(in_test_dir("list-empty"_s), SortAscending, { "."_s, ".."_s });
    check_list(in_test_dir("list-ůtf8"_s), SortAscending, { "."_s, ".."_s, "hýždě"_s, "šňůra"_s });

    check_fails([] { return Path::list("nonexistent"_s); },
                is_windows ? "Path::list(): can't list nonexistent: error 3 ("_s
                           : "Path::list(): can't list nonexistent: error 2 ("_s);
}

#ifndef _WIN32
void test_symlinks()
{
    const String dir = in_test_dir("list-symlinks"_s);
    fm_assert(Path::make(Path::join(dir, "dir"_s)));
    fm_assert(Path::write(Path::join(dir, "file"_s), file_data));
    const String dir_symlink = Path::join(dir, "dir-symlink"_s), file_symlink = Path::join(dir, "file-symlink"_s);
    remove_if_exists(dir_symlink);
    remove_if_exists(file_symlink);
    fm_assert(::symlink("dir", dir_symlink.data()) == 0);
    fm_assert(::symlink("file", file_symlink.data()) == 0);

    fm_assert(Path::isDirectory(dir_symlink));
    fm_assert(!Path::isDirectory(file_symlink));
    fm_assert(Path::make(dir_symlink));
    check_fails([&] { return Path::make(file_symlink); },
                error_for("Path::make(): "_s, file_symlink, " exists but is not a directory\n"_s));
    fm_assert(Path::size(file_symlink) == file_data.size());

    using enum Path::ListFlag;
    check_list(dir, SortAscending|SkipDirectories, { "file"_s, "file-symlink"_s });
    check_list(dir, SortAscending|SkipFiles, { "."_s, ".."_s, "dir"_s, "dir-symlink"_s });
    check_list(dir, SortAscending|SkipSpecial,
               { "."_s, ".."_s, "dir"_s, "dir-symlink"_s, "file"_s, "file-symlink"_s });
}
#endif

void test_size()
{
    fm_assert(Path::size(in_test_dir("file"_s)) == file_data.size());
    fm_assert(Path::size(in_test_dir("fileX"_s).exceptSuffix(1)) == file_data.size());
    fm_assert(Path::size(in_test_dir("hýždě"_s)) == file_data.size());
    fm_assert(Path::size(in_test_dir("empty"_s)) == size_t{0});

    check_fails([] { return Path::size("nonexistent"_s); }, "Path::size(): can't open nonexistent: error 2 ("_s);
    check_fails([] { return Path::size(test_dir()); },
                is_windows ? error_for("Path::size(): can't open "_s, test_dir(), ": error 13 ("_s)
                           : error_for("Path::size(): "_s, test_dir(), " is a directory\n"_s));
#ifdef __linux__
    check_fails([] { return Path::size("/proc/zoneinfo"_s); }, "Path::size(): /proc/zoneinfo is not seekable\n"_s);
#endif
}

void set_modification_time(StringView path, int64_t ns)
{
#ifdef _WIN32
    ScratchBuffer<wchar_t> buffer;
    const HANDLE handle = CreateFileW(utf8_to_utf16(buffer, path), FILE_WRITE_ATTRIBUTES,
                                      FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    fm_assert(handle != INVALID_HANDLE_VALUE);
    const auto intervals = uint64_t(ns / 100 + 116444736000000000);
    const FILETIME time{ DWORD(intervals), DWORD(intervals >> 32) };
    fm_assert(SetFileTime(handle, nullptr, nullptr, &time));
    fm_assert(CloseHandle(handle));
#else
    constexpr int64_t second = 1'000'000'000;
    timespec time{};
    time.tv_sec = time_t(ns / second);
    time.tv_nsec = long(ns % second);
    const timespec times[2] { time, time };
    fm_assert(::utimensat(AT_FDCWD, String::nullTerminatedView(path).data(), times, 0) == 0);
#endif
}

void check_modified_now(StringView path)
{
    constexpr int64_t second = 1'000'000'000;
    const auto time = Path::lastModification(path);
    fm_assert(time);
    const auto age = int64_t{std::time(nullptr)} * second - *time;
    fm_assert(age > -10*second && age < 10*second);
}

void test_last_modification()
{
    for (const auto name : { "modified"_s, "změněný"_s })
    {
        const String path = in_test_dir(name);
        fm_assert(Path::write(path, "a"_s));
        check_modified_now(path);
        check_modified_now((path + "X"_s).exceptSuffix(1));
    }
    fm_assert(Path::lastModification(test_dir()));

    // 2026-10-25 00:30 and 01:30 UTC are both 02:30 in central Europe, where clocks go back at 01:00 UTC.
    for (const int64_t seconds : { 1792888200, 1792891800 })
    {
        const String path = in_test_dir("modified"_s);
        const int64_t ns = seconds * 1'000'000'000 + 123'456'700;
        set_modification_time(path, ns);
        fm_assert(Path::lastModification(path) == ns);
    }

    check_fails([] { return Path::lastModification("nonexistent"_s); },
                "Path::lastModification(): can't stat nonexistent: error 2 ("_s);
}

void test_read()
{
    ScratchBuffer<char> buffer;
    for (const auto name : { "file"_s, "hýždě"_s })
    {
        const String path = in_test_dir(name), longer = path + "X"_s;
        for (const StringView p : { StringView{path}, longer.exceptSuffix(1) })
        {
            const auto data = Path::read(p);
            fm_assert(data);
            fm_assert_equal(file_data, StringView{ArrayView<const char>{*data}});
            const auto string = Path::readString(p);
            fm_assert(string);
            fm_assert_equal(file_data, StringView{*string});
            fm_assert(*string->end() == '\0');
            check_read(buffer, p, file_data);
        }
    }

    // The text doesn't repeat every 4096 bytes, so a chunk in the wrong place shows.
    String long_data{ValueInit, 10007};
    for (size_t i = 0; i < long_data.size(); i++)
        long_data[i] = (char)('0' + i % 73);
    fm_assert(Path::write(in_test_dir("long"_s), long_data));
    check_read(buffer, in_test_dir("long"_s), long_data);
    check_read(buffer, in_test_dir("file"_s), file_data);
    check_read(buffer, in_test_dir("empty"_s), ""_s);

    const auto empty = Path::read(in_test_dir("empty"_s));
    fm_assert(empty && empty->isEmpty());
    const auto empty_string = Path::readString(in_test_dir("empty"_s));
    fm_assert(empty_string && empty_string->isEmpty());

    const String directory_error =
        is_windows ? error_for("Path::read(): can't open "_s, test_dir(), ": error 13 ("_s)
                   : error_for("Path::read(): "_s, test_dir(), " is a directory\n"_s);
    check_fails([] { return Path::read(test_dir()); }, directory_error);
    check_fails([] { return Path::readString(test_dir()); }, directory_error);
    constexpr auto nonexistent_error = "Path::read(): can't open nonexistent: error 2 ("_s;
    check_fails([] { return Path::read("nonexistent"_s); }, nonexistent_error);
    check_fails([] { return Path::readString("nonexistent"_s); }, nonexistent_error);
    check_read_fails(test_dir(), is_windows ? EACCES : EISDIR);
    check_read_fails("nonexistent"_s, ENOENT);

#ifdef __linux__
    const auto not_seekable = Path::readString("/proc/zoneinfo"_s);
    fm_assert(not_seekable);
    fm_assert(!not_seekable->isEmpty());
    fm_assert(!not_seekable->contains('\0'));
    fm_assert(*not_seekable->end() == '\0');

    int fds[2];
    fm_assert(pipe(fds) == 0);
    fm_assert(write(fds[1], long_data.data(), long_data.size()) == (ssize_t)long_data.size());
    fm_assert(close(fds[1]) == 0);
    char pipe_path[32];
    const size_t length = snformat(pipe_path, "/proc/self/fd/{}", fds[0]);
    check_read(buffer, StringView{pipe_path, length}, long_data);
    fm_assert(close(fds[0]) == 0);
#endif
}

void test_write()
{
    for (const auto name : { "written"_s, "zapsaný hýždě"_s })
    {
        const String path = in_test_dir(name), longer = path + "X"_s;
        for (const StringView p : { StringView{path}, longer.exceptSuffix(1) })
        {
            remove_if_exists(path);
            fm_assert(Path::write(p, file_data));
            check_file(path, file_data);
            fm_assert(Path::write(p, "hello"_s));
            fm_assert(Path::append(p, file_data));
            check_file(path, "hello"_s + file_data);
            fm_assert(Path::append(p, nullptr));
            check_file(path, "hello"_s + file_data);
            fm_assert(Path::write(p, nullptr));
            check_file(path, ""_s);

            remove_if_exists(path);
            fm_assert(Path::append(p, file_data));
            check_file(path, file_data);
        }
    }

    const auto error_number = is_windows ? ": error 13 ("_s : ": error 21 ("_s;
    check_fails([] { return Path::write(test_dir(), nullptr); },
                error_for("Path::write(): can't open "_s, test_dir(), error_number));
    check_fails([] { return Path::append(test_dir(), nullptr); },
                error_for("Path::append(): can't open "_s, test_dir(), error_number));
}

void test_copy()
{
    Array<int> data{NoInit, 150'000};
    for (size_t i = 0; i < data.size(); i++)
        data[i] = 4678641 + int(i);
    const auto bytes = StringView{arrayCast<const char>(ArrayView<const int>{data})};

    const String from = in_test_dir("copy-source"_s), to = in_test_dir("copy-destination"_s);
    fm_assert(Path::write(from, bytes));
    remove_if_exists(to);
    fm_assert(Path::copy(from, to));
    fm_assert(Path::readString(to) == bytes);
    remove_if_exists(to);
    fm_assert(Path::copy((from + "X"_s).exceptSuffix(1), (to + "X"_s).exceptSuffix(1)));
    fm_assert(Path::readString(to) == bytes);
    fm_assert(Path::copy(in_test_dir("empty"_s), to));
    check_file(to, ""_s);
    fm_assert(Path::copy(in_test_dir("hýždě"_s), in_test_dir("kopie hýždě"_s)));
    check_file(in_test_dir("kopie hýždě"_s), file_data);

    check_fails([&] { return Path::copy(from, test_dir()); },
                error_for("Path::copy(): can't open "_s, test_dir(),
                          is_windows ? " for writing: error 13 ("_s : " for writing: error 21 ("_s));
    check_fails([&] { return Path::copy(test_dir(), to); },
                is_windows ? error_for("Path::copy(): can't open "_s, test_dir(), " for reading: error 13 ("_s)
                           : error_for("Path::copy(): can't read from "_s, test_dir(), " which is a directory\n"_s));
    check_fails([&] { return Path::copy("nonexistent"_s, to); },
                "Path::copy(): can't open nonexistent for reading: error 2 ("_s);
}

void check_copy_same_file(StringView from, StringView to)
{
    fm_assert(Path::write(from, file_data));
    String warning;
    {
        const Corrade::Utility::Warning redirect{&warning};
        fm_assert(Path::copy(from, to));
    }
    fm_assert_equal(""_s.join({"Path::copy(): "_s, from, " and "_s, to, " are the same file, nothing to do\n"_s}),
                    warning);
    check_file(from, file_data);
}

void test_copy_same_file()
{
    const String file = in_test_dir("copy-same-file"_s), hard_link = in_test_dir("copy-same-file-link"_s);
    check_copy_same_file(file, file);
    check_copy_same_file(file, in_test_dir("./copy-same-file"_s));

    remove_if_exists(hard_link);
#ifdef _WIN32
    ScratchBuffer<wchar_t> wide_link, wide_file;
    fm_assert(CreateHardLinkW(utf8_to_utf16(wide_link, hard_link), utf8_to_utf16(wide_file, file), nullptr));
#else
    fm_assert(::link(file.data(), hard_link.data()) == 0);
#endif
    check_copy_same_file(file, hard_link);
}

void test_copy_truncate()
{
    const String from = in_test_dir("copy-short"_s), to = in_test_dir("copy-longer"_s);
    fm_assert(Path::write(from, "hello"_s));
    fm_assert(Path::write(to, file_data));
#ifdef _WIN32
    {
        // Windows opens a mapped file for writing but doesn't truncate it.
        const auto mapped = Path::map(to);
        fm_assert(mapped);
        check_fails([&] { return Path::copy(from, to); },
                    error_for("Path::copy(): can't truncate "_s, to, ": error 13 ("_s));
        check_file(to, file_data);
    }
#else
    // Linux can't truncate a device, and the copy has to succeed anyway.
    fm_assert(Path::copy(from, "/dev/null"_s));
#endif
    fm_assert(Path::copy(from, to));
    check_file(to, "hello"_s);
}

void test_io_errors()
{
#ifdef _WIN32
    const String locked = in_test_dir("locked"_s);
    fm_assert(Path::write(locked, "hello"_s));
    const FileLock lock{locked};
    const StringView unreadable = locked, unwritable = locked;
#elifdef __linux__
    constexpr auto unreadable = "/proc/self/mem"_s, unwritable = "/dev/full"_s;
#endif
#if defined _WIN32 || defined __linux__
    const String read_error = error_for("Path::read(): can't read from "_s, unreadable, ": error "_s);
    check_fails([&] { return Path::read(unreadable); }, read_error);
    check_fails([&] { return Path::readString(unreadable); }, read_error);
    check_read_fails(unreadable, is_windows ? EACCES : EIO);
    check_fails([&] { return Path::copy(unreadable, in_test_dir("copied"_s)); },
                error_for("Path::copy(): can't read from "_s, unreadable, ": error "_s));
    check_fails([&] { return Path::copy(in_test_dir("file"_s), unwritable); },
                error_for("Path::copy(): can't write to "_s, unwritable, ": error "_s));

    // Short data stays in the FILE buffer, so only closing the file fails. Long data fails in fwrite().
    const String long_data{ValueInit, 1024*1024};
    for (const StringView data : { "hello"_s, StringView{long_data} })
    {
        check_fails([&] { return Path::write(unwritable, data); },
                    error_for("Path::write(): can't write to "_s, unwritable, ": error "_s));
        check_fails([&] { return Path::append(unwritable, data); },
                    error_for("Path::append(): can't write to "_s, unwritable, ": error "_s));
    }
#endif
}

template<typename T> StringView mapped_text(const Array<T, Path::MapDeleter>& mapped)
{
    return ArrayView<const char>{mapped.data(), mapped.size()};
}

void test_map_file()
{
    for (const auto name : { "mapped"_s, "mapovaný hýždě"_s })
    {
        const String path = in_test_dir(name), longer = path + "X"_s;
        for (const StringView p : { StringView{path}, longer.exceptSuffix(1) })
        {
            fm_assert(Path::write(path, file_data));
            {
                const auto mapped = Path::mapRead(p);
                fm_assert(mapped);
                fm_assert_equal(file_data, mapped_text(*mapped));
            }
            {
                auto mapped = Path::map(p);
                fm_assert(mapped);
                fm_assert_equal(file_data, mapped_text(*mapped));
                (*mapped)[2] = '\xCA';
                (*mapped)[3] = '\xFE';
            }
            check_file(path, "\xCA\xFE\xCA\xFE\r\n\0\xDE\xAD\xBE\xEF"_s);

            remove_if_exists(path);
            {
                auto mapped = Path::mapWrite(p, file_data.size());
                fm_assert(mapped);
                fm_assert_equal(file_data.size(), mapped->size());
                Corrade::Utility::copy(ArrayView<const char>{file_data}, *mapped);
            }
            check_file(path, file_data);

            {
                const auto mapped = Path::mapWrite(p, 0);
                fm_assert(mapped && mapped->isEmpty());
            }
            check_file(path, ""_s);
            {
                const auto mapped = Path::map(p);
                fm_assert(mapped && mapped->isEmpty());
            }
            {
                const auto mapped = Path::mapRead(p);
                fm_assert(mapped && mapped->isEmpty());
            }
        }
    }

    check_fails([] { return Path::map("nonexistent"_s); }, "Path::map(): can't open nonexistent: error 2 ("_s);
    check_fails([] { return Path::mapRead("nonexistent"_s); },
                "Path::mapRead(): can't open nonexistent: error 2 ("_s);

    const auto error_number = is_windows ? ": error 5 ("_s : ": error 21 ("_s;
    check_fails([] { return Path::map(test_dir()); },
                error_for("Path::map(): can't open "_s, test_dir(), error_number));
    check_fails([] { return Path::mapWrite(test_dir(), 64); },
                error_for("Path::mapWrite(): can't open "_s, test_dir(), error_number));
    check_fails([] { return Path::mapRead(test_dir()); },
                is_windows ? error_for("Path::mapRead(): can't open "_s, test_dir(), ": error 5 ("_s)
                           : error_for("Path::mapRead(): "_s, test_dir(), " is a directory\n"_s));
}

MappedFile to_const(Optional<Array<char, Path::MapDeleter>> mapped)
{
    if (!mapped)
        return {};
    const auto size = mapped->size();
    const auto deleter = mapped->deleter();
    return MappedFile{InPlace, mapped->release(), size, deleter};
}

// Windows can't write to a file while it's mapped. Elsewhere the mapping shows what was written.
void test_write_while_mapped()
{
    static constexpr auto initial = "hello this is a file"_s;
    const String path = in_test_dir("written-while-mapped"_s);
    const String zeros{ValueInit, initial.size()};

    struct Case { MappedFile (*map)(StringView path); bool can_modify, is_zeroed; };
    static constexpr Case cases[] = {
        { [](StringView p) { return to_const(Path::map(p)); },                      true,  false },
        { [](StringView p) { return Path::mapRead(p); },                            false, false },
        { [](StringView p) { return to_const(Path::mapWrite(p, initial.size())); }, true,  true  },
    };

    for (const auto& x : cases)
        for (const auto written : { "HELLO THIS IS A FILE"_s, "HELLO THIS IS A FI"_s, "HELLO THIS IS A FILE!!"_s })
        {
            fm_assert(Path::write(path, initial));
            String expected = x.is_zeroed ? StringView{zeros} : initial;
            {
                const auto mapped = x.map(path);
                fm_assert(mapped);
                const auto text = mapped_text(*mapped);
                fm_assert_equal(StringView{expected}, text);
#ifdef _WIN32
                check_fails([&] { return Path::write(path, written); }, "Path::write(): "_s);
#else
                fm_assert(Path::write(path, written));
                fm_assert((written + zeros).prefix(initial.size()) == text);
                expected = written;
#endif
                check_file(path, expected);
                if (x.can_modify)
                    const_cast<char&>(text.front()) = expected[0] = 'Y';
                check_file(path, expected);
            }
            check_file(path, expected);
        }
}

} // namespace

void test_path()
{
    make_fixtures();

#ifdef _WIN32
    test_utf8_to_utf16();
    test_utf16_to_utf8();
#endif
    test_native_separators();
    test_split_path();
    test_split_windows();
    test_split_flags();
    test_split_extension();
    test_join();

    test_exists();
    test_make();
    test_remove();
    test_move();

    test_current_directory();
    test_library_location();
    test_system_directories();
    test_create_temporary_file();
    test_list();
#ifndef _WIN32
    test_symlinks();
#endif
    test_size();
    test_last_modification();

    test_read();
    test_write();
    test_copy();
    test_copy_same_file();
    test_copy_truncate();
    test_io_errors();

    test_map_file();
    test_write_while_mapped();
}

} // namespace floormat::Test
