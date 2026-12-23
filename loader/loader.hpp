#pragma once
#include "compat/defs.hpp"
#include "compat/borrowed-ptr-fwd.hpp"
#include "src/pass-mode.hpp"
#include "policy.hpp"
#include <cr/StringView.h>

//namespace Magnum { using Vector2ub = Math::Vector2<unsigned char>; }
namespace Magnum::Trade { template<uint32_t> class ImageData; using ImageData2D = ImageData<2>; }
namespace floormat::detail::loader { bool system_init(struct loader_impl& L); }

namespace floormat {

struct scenery_cell;
namespace Serialize {}

struct anim_def;
class anim_atlas;
struct anim_cell;
struct scenery_proto;
struct vobj_cell;
class ground_atlas;
struct ground_cell;
struct wall_cell;
class wall_atlas;
struct scenery_proto;
struct json_wrapper;
class sprite_atlas;

struct placeholder_anim_params
{
    u32 fps = 0, nframes = 1;
};

struct loader_
{
    virtual void destroy() = 0;
    virtual StringView shader(StringView filename) noexcept = 0;
    virtual ArrayView<const void> font() noexcept = 0;
    virtual Trade::ImageData2D make_error_texture(Vector2ui size, PixelFormat format) = 0;
    virtual Trade::ImageData2D make_error_texture(Vector2ui size, PixelFormat format, Vector4ub color) = 0;
    virtual Trade::ImageData2D texture(StringView prefix, StringView filename) noexcept(false) = 0;
    virtual Trade::ImageData2D image(StringView path) noexcept(false) = 0;
    virtual sprite_atlas& atlas() noexcept = 0;

    virtual const bptr<class ground_atlas>& ground_atlas(StringView filename, loader_policy policy = loader_policy::DEFAULT) noexcept(false) = 0;
    virtual const bptr<class wall_atlas>& wall_atlas(StringView name, loader_policy policy = loader_policy::DEFAULT) noexcept(false) = 0;
    virtual bptr<class anim_atlas> anim_atlas(StringView name, StringView dir, loader_policy policy = loader_policy::DEFAULT) noexcept(false) = 0;
    virtual const struct scenery_proto& scenery(StringView name, loader_policy policy = loader_policy::DEFAULT) = 0;

    virtual ArrayView<const ground_cell> ground_atlas_list() noexcept(false) = 0;
    virtual ArrayView<const wall_cell> wall_atlas_list() = 0;
    virtual ArrayView<const anim_cell> anim_atlas_list() = 0;
    virtual ArrayView<const scenery_cell> scenery_list() = 0;

    virtual StringView startup_directory() noexcept = 0;
    static StringView strip_prefix(StringView name);
    virtual const vobj_cell& vobj(StringView name) = 0;
    virtual ArrayView<const struct vobj_cell> vobj_list() = 0;
    static StringView make_atlas_path(char(&buf)[fm_FILENAME_MAX], StringView dir, StringView name, StringView extension = {});
    [[nodiscard]] static bool check_atlas_name(StringView name) noexcept;

    virtual const wall_cell& invalid_wall_atlas() = 0;
    virtual bptr<class wall_atlas> make_placeholder_wall_atlas(StringView name) = 0;
    virtual const ground_cell& invalid_ground_atlas() = 0;
    virtual bptr<class ground_atlas> make_placeholder_ground_atlas(StringView name) = 0;
    virtual const anim_cell& invalid_anim_atlas() = 0;
    virtual bptr<class anim_atlas> make_placeholder_anim_atlas(StringView name, placeholder_anim_params params) = 0;
    virtual const scenery_cell& invalid_scenery_atlas() = 0;

    /** \deprecated{internal use only}*/ [[nodiscard]]
    virtual bptr<class ground_atlas> get_ground_atlas(StringView name, Vector2ub size, pass_mode pass) noexcept(false) = 0;
    /** \deprecated{internal use only}*/ [[nodiscard]]
    virtual bptr<class wall_atlas> get_wall_atlas(StringView name) noexcept(false) = 0;
    /** \deprecated{internal use only}*/ [[nodiscard]]
    virtual bptr<class anim_atlas> get_anim_atlas(StringView path) noexcept(false) = 0;
    /** \deprecated{internal use only}*/ [[nodiscard]]
    virtual struct scenery_proto get_scenery(StringView filename, const scenery_cell& c) noexcept(false) = 0;

    virtual ~loader_() noexcept;
    fm_DISABLE_COPY(loader_);
    fm_DISABLE_MOVE(loader_);

    static bool maybe_init_system();
    static loader_& get_loader();

    static constexpr auto INVALID = "<invalid>"_s;
    static constexpr auto ANIM_PATH = "art/anim/"_s;
    static constexpr auto SCENERY_PATH = "art/scenery/"_s;
    static constexpr auto TEMP_PATH = "../../../"_s;
    static constexpr auto VOBJ_PATH = "art/vobj/"_s;
    static constexpr auto GROUND_TILESET_PATH = "art/ground/"_s;
    static constexpr auto WALL_TILESET_PATH = "art/walls/"_s;

protected:
    static anim_def deserialize_anim_def(StringView filename) noexcept(false);

    loader_();
};

extern loader_& loader; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

} // namespace floormat
