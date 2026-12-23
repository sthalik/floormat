#include "impl.hpp"
#include "compat/exception.hpp"
#include "compat/path.hpp"
#include "compat/scratch-buffer.inl"
#include "compat/strerror.hpp"
#include <cr/ScopeGuard.h>
#include <mg/ImageData.h>
#include <mg/AbstractImporter.h>

namespace floormat::detail::loader {

Trade::ImageData2D loader_impl::image(StringView path) noexcept(false)
{
    ensure_plugins();
    floormat::ScratchBuffer<char> buffer;
    if (!Path::read(buffer, path))
    {
        char errbuf[128];
        fm_throw("can't open image '{}': {}", path, get_error_string(errbuf));
    }
    if (!image_importer->openMemory(ArrayView<const void>{buffer.data(), buffer.size()}))
        fm_throw("can't open image '{}'", path);
    ScopeGuard _{&*image_importer, [](Trade::AbstractImporter* x) { x->close(); }};
    auto img = image_importer->image2D(0);
    if (!img)
        fm_throw("can't decode image '{}'", path);
    auto ret = move(*img);
    return ret;
}

} // namespace floormat::detail::loader
