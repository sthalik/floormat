#include "impl.hpp"
#include "compat/assert.hpp"
#include "compat/defs.hpp"
#include "compat/array-size.hpp"
#include "compat/exception.hpp"
#include "compat/strerror.hpp"
#include "compat/path.hpp"
#include "compat/scratch-buffer.inl"
#include <cerrno>
#include <cstring>
#include <cr/ScopeGuard.h>
#include <mg/ImageData.h>

namespace floormat::detail::loader {

[[fm_noinline]]
Trade::ImageData2D loader_impl::texture(StringView prefix, StringView filename_) noexcept(false)
{
    fm_assert(!maybe_init_system());
    ensure_plugins();

    constexpr usize max_extension_length = 16;
    const auto N = prefix.size();
    if (N > 0) [[likely]]
        fm_assert(prefix[N-1] == '/');
    fm_soft_assert(filename_.size() + prefix.size() + max_extension_length + 1 < fm_FILENAME_MAX);
    fm_soft_assert(check_atlas_name(filename_));
    fm_assert(image_importer);
    fm_assert(tga_importer);
    fm_assert(jxl_importer);

    char buf[fm_FILENAME_MAX];
    const auto path_no_ext = make_atlas_path(buf, prefix, filename_);
    const auto len = path_no_ext.size();
    floormat::ScratchBuffer<char> buffer;
    int error = ENOENT;

    for (auto extension : { ".jxl"_s, ".tga"_s, ".png"_s, })
    {
        fm_soft_assert(len + extension.size() < array_size(buf));
        std::memcpy(buf + len, extension.data(), extension.size());
        buf[len + extension.size()] = '\0';
        auto path = StringView{buf, len + extension.size(), StringViewFlag::NullTerminated};
        fm_debug_assert(path.size() < array_size(buf));
        auto& importer = extension == ".tga"_s ? tga_importer : extension == ".jxl"_s ? jxl_importer : image_importer;
        if (!Path::read(buffer, path))
        {
            if (errno != ENOENT)
                error = errno;
        }
        else if (importer->openMemory(ArrayView<const void>{buffer.data(), buffer.size()}))
        {
            ScopeGuard _{&*importer, [](Trade::AbstractImporter* x) { x->close(); }};
            fm_soft_assert(importer->image2DCount() == 1);
            auto img = importer->image2D(0);
            if (!img)
                fm_abort("can't allocate image for '%s'", buf);
            auto ret = move(*img);
            return ret;
        }
    }

    const auto path = Path::currentDirectory();
    buf[len] = '\0';
    char errbuf[128];
    fm_throw("can't open image '{}' (cwd '{}'): {}",
             buf, path ? StringView{*path} : "(null)"_s, get_error_string(errbuf, error));
}

} // namespace floormat::detail::loader
