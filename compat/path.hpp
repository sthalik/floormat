#pragma once
#include <type_traits>
#include <cr/Containers.h>
#include <cr/EnumSet.h>

namespace floormat { template<typename T> class ScratchBuffer; }

namespace floormat::Path::Implementation {

template<typename T> concept CString =
    std::is_same_v<std::decay_t<T>, char*> || std::is_same_v<std::decay_t<T>, const char*>;

struct FunctionPointer
{
    template<typename R, typename... Args>
    FunctionPointer(R(*address)(Args...)) : address{reinterpret_cast<const void*>(address)} {}

    const void* address;
};

} // namespace floormat::Path::Implementation

namespace floormat::Path {

class MapDeleter;

enum class ListFlag : unsigned char
{
    SkipDotAndDotDot = 1 << 0,
    SkipFiles        = 1 << 1,
    SkipDirectories  = 1 << 2,
    SkipSpecial      = 1 << 3,
    SortAscending    = 1 << 4 | 1 << 5,
    SortDescending   = 1 << 5,
};
using ListFlags = EnumSet<ListFlag>;
CORRADE_ENUMSET_OPERATORS(ListFlags)

#if defined CORRADE_TARGET_WINDOWS || defined CORRADE_TARGET_EMSCRIPTEN
String fromNativeSeparators(String path);
String toNativeSeparators(String path);
#else
StringView fromNativeSeparators(StringView path);
StringView toNativeSeparators(StringView path);
#endif

Pair<StringView, StringView> split(StringView path);
StringView path(StringView filename);
StringView filename(StringView path);
Pair<StringView, StringView> splitExtension(StringView path);
String join(StringView path, StringView filename);
String join(const StringIterable& paths);
// Overwrites buffer with the joined path and returns a view on it. No path may point into buffer.
StringView join(ScratchBuffer<char>& buffer, const StringIterable& paths);
// Without this, buffer would convert to StringView and be taken for the path.
StringView join(ScratchBuffer<char>& buffer, StringView filename) = delete;

bool exists(StringView filename);
bool isDirectory(StringView path);
bool make(StringView path);
bool remove(StringView path);
bool move(StringView from, StringView to);

Optional<String> libraryLocation(const void* address);
Optional<String> libraryLocation(Implementation::FunctionPointer address);
Optional<String> executableLocation();
Optional<String> currentDirectory();
Optional<String> homeDirectory();
Optional<String> configurationDirectory(StringView name);
Optional<String> temporaryDirectory();
// Creates an empty file in temporaryDirectory(). The guard deletes it and must not outlive the name.
// When it fails, it prints an error and returns an empty name.
Pair<String, ScopeGuard> createTemporaryFile(StringView prefix, StringView suffix);

Optional<Array<String>> list(StringView path, ListFlags flags = {});
Optional<size_t> size(StringView filename);
// Returns nanoseconds since the Unix epoch.
Optional<int64_t> lastModification(StringView filename);

Optional<Array<char>> read(StringView filename);
// Overwrites buffer with the file's bytes. When it fails, it sets errno
// and, unlike the other functions here, prints nothing.
bool read(ScratchBuffer<char>& buffer, StringView filename);
Optional<String> readString(StringView filename);
bool write(StringView filename, ArrayView<const void> data);
bool append(StringView filename, ArrayView<const void> data);
bool copy(StringView from, StringView to);

// A char array would be written with its terminating zero. Pass it as a StringView or an ArrayView.
template<Implementation::CString T> bool write(const StringView& filename, T&& string) = delete;
template<Implementation::CString T> bool append(const StringView& filename, T&& string) = delete;

Optional<Array<char, MapDeleter>> map(StringView filename);
Optional<Array<const char, MapDeleter>> mapRead(StringView filename);
Optional<Array<char, MapDeleter>> mapWrite(StringView filename, size_t size);

class MapDeleter
{
#ifdef CORRADE_TARGET_UNIX
    int _fd = 0;

public:
    constexpr explicit MapDeleter() = default;
    constexpr explicit MapDeleter(int fd) noexcept : _fd{fd} {}
#else
    void* _hFile = nullptr;
    void* _hMap = nullptr;

public:
    constexpr explicit MapDeleter() = default;
    constexpr explicit MapDeleter(void* hFile, void* hMap) noexcept : _hFile{hFile}, _hMap{hMap} {}
#endif
    void operator()(const char* data, size_t size);
};

} // namespace floormat::Path
