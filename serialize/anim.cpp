#include "anim.hpp"
#include "lisp-plist.hpp"
#include "compat/exception.hpp"
#include <utility>

namespace floormat {

static void read_value(const lisp_file& file, const lisp::item& x, anim_scale& scale)
{
    float factor = 0;
    u32 width = 0, height = 0;
    lisp_plist_reader plist{file, x};
    plist.optional_field("factor"_s, factor);
    plist.optional_field("width"_s, width);
    plist.optional_field("height"_s, height);
    plist.check_unknown_keys();

    if (file.items_of(x).size() != 2)
        file.error_at(x, "expected one of :factor, :width and :height");
    else if (factor > 0 && factor <= 1)
        scale = anim_scale::ratio{factor};
    else if (width || height)
        scale = anim_scale::fixed{width ? width : height, width != 0};
    else
        file.error_at(x, "expected a :factor above 0 and up to 1, or a :width or :height above 0");
}

static void write_value(lisp::writer& writer, const anim_scale& scale)
{
    writer.begin_list();
    switch (scale.type)
    {
    case anim_scale_type::fixed:
        writer.write_keyword(scale.f.is_width ? "width"_s : "height"_s);
        writer.write_integer(scale.f.width_or_height);
        break;
    case anim_scale_type::ratio:
        writer.write_keyword("factor"_s);
        writer.write_float(scale.r.f);
        break;
    case anim_scale_type::invalid:
    case anim_scale_type::COUNT:
        fm_throw("invalid anim_scale_type '{}'", (u32)scale.type);
    }
    writer.end_list();
}

template<maybe_const<anim_frame> T, typename F> static void visit_fields(T& x, F& f)
{
    f.optional_field("ground"_s, x.ground);
    f.optional_field("offset"_s, x.offset);
    f.optional_field("size"_s, x.size);
}

template<maybe_const<anim_group> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("name"_s, x.name);
    f.optional_field("mirror-from"_s, x.mirror_from);
    f.optional_field("ground"_s, x.ground);
    f.optional_field("offset"_s, x.offset);
    f.optional_field("z-offset"_s, x.z_offset);
    f.optional_field("depth-offset"_s, x.depth_offset);
    if (x.mirror_from.isEmpty())
        f.optional_field("frames"_s, x.frames);
}

template<maybe_const<anim_def> T, typename F> static void visit_fields(T& x, F& f)
{
    f.required_field("object-name"_s, x.object_name);
    f.optional_field("anim-name"_s, x.anim_name);
    f.optional_field("pixel-size"_s, x.pixel_size);
    f.required_field("scale"_s, x.scale);
    f.optional_field("nframes"_s, x.nframes);
    f.optional_field("fps"_s, x.fps);
    f.optional_field("action-frame"_s, x.action_frame);
    f.optional_field("action-frame-2"_s, x.action_frame2);
    f.optional_field("ambient"_s, x.ambient);
    f.optional_field("light-coefficient"_s, x.light_coefficient, 1);
    f.required_field("groups"_s, x.groups);
}

void read_value(const lisp_file& file, const lisp::item& x, anim_def& value) noexcept(false)
{
    read_value<anim_def>(file, x, value);
    if (!(value.ambient >= 0 && value.ambient <= max_ambient))
        file.error_at(x, "expected :ambient from 0 to {}", max_ambient);
    if (!(value.light_coefficient >= 0 && value.light_coefficient <= max_light_coefficient))
        file.error_at(x, "expected :light-coefficient from 0 to {}", max_light_coefficient);
}

void write_value(lisp::writer& writer, const anim_def& value) noexcept(false) { write_value<anim_def>(writer, value); }

} // namespace floormat
