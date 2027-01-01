#include "atlas.hpp"
#include "compat/debug.hpp"
#include "compat/exception.inl"
#include "compat/sysexits.hpp"
#include "compat/fix-argv0.hpp"
#include "compat/path.hpp"
#include "loader/loader.hpp"
#include "serialize/anim.hpp"
#include <cr/GrowableArray.h>
#include <cr/Pair.h>
#include <cr/Arguments.h>
#include <cr/DebugStl.h>
#include <mg/Functions.h>
#include <opencv2/core/mat.hpp>
#include <opencv2/imgproc/imgproc.hpp>
#include <opencv2/imgcodecs/imgcodecs.hpp>

using namespace floormat;

using floormat::Serialize::anim_atlas_;

namespace {

struct options
{
    String input_dir, input_file, output_dir;
    usize nframes = 0;
    anim_scale scale;
    u32 num_threads = 0;
    u32 jxl_effort = 11;
};

struct image_bounds_tuple
{
    cv::Vec2i start, end;
    bool ret;
};

[[nodiscard]]
image_bounds_tuple find_image_bounds(const cv::Mat4b& mat) noexcept
{
    cv::Vec2i start{mat.cols, mat.rows}, end{0, 0};
    for (int y = 0; y < mat.rows; y++)
    {
        const auto* ptr = mat.ptr<cv::Vec4b>(y);
        for (int x = 0; x < mat.cols; x++)
        {
            enum {R, G, B, A};
            if (cv::Vec4b px = ptr[x]; px[A] != 0)
            {
                start[0] = Math::min(x, start[0]);
                start[1] = Math::min(y, start[1]);
                end[0] = Math::max(x+1, end[0]);
                end[1] = Math::max(y+1, end[1]);
            }
        }
    }
    if (start[0] < end[0] && start[1] < end[1])
        return {start, end, true};
    else
        return {{}, {}, false};
}

[[nodiscard]]
bool load_file(anim_group& group, options& opts, anim_atlas_& atlas, StringView filename)
{
    auto mat = [&]{
        cv::Mat mat = cv::imread(filename, cv::IMREAD_UNCHANGED);
        if (mat.empty() || mat.type() != CV_8UC4)
        {
            Error{} << "error: failed to load" << filename << "as RGBA32 image";
            return cv::Mat4b{};
        }
        return cv::Mat4b(move(mat));
    }();

    if (mat.empty())
        return false;

    auto [start, end, bounds_ok] = find_image_bounds(mat);

    if (!bounds_ok)
    {
        Error{} << "error: no valid image data in" << filename;
        return false;
    }

    cv::Size size{end - start};
    if (opts.scale.type != anim_scale_type::ratio)
    {
        float new_width = opts.scale.scale_to_({(unsigned)size.width, (unsigned)size.height})[0];
        opts.scale = anim_scale::ratio{new_width / (float)size.width};
    }

    cv::Size dest_size;
    {
        auto xy = opts.scale.scale_to({(unsigned)size.width, (unsigned)size.height});
        dest_size = cv::Size{(int)xy[0], (int)xy[1]};
    }

    const auto factor = (float)dest_size.width / (float)size.width;

    if (size.width < dest_size.width || size.height < dest_size.height)
    {
        Error{} << "error: refusing to upscale image" << filename;
        return false;
    }

    // Premultiply before resizing, else Lanczos bleeds transparent texels' junk
    // RGB into opaque edges as dark fringes. Float round-trip: 8-bit premultiply
    // would crush low-alpha RGB. Divide back out so the PNG stays straight-alpha.
    cv::Mat4f srcf;
    mat({start, size}).convertTo(srcf, CV_32FC4, 1./255);
    srcf.forEach([](cv::Vec4f& px, const int*) {
        px[0] *= px[3];
        px[1] *= px[3];
        px[2] *= px[3];
    });

    cv::Mat4f resizedf;
    cv::resize(srcf, resizedf, dest_size, 0, 0, cv::INTER_LANCZOS4);

    resizedf.forEach([](cv::Vec4f& px, const int*) {
        // Can't lean on cv::divide: for float, 0/0 -> NaN (only the *integer*
        // overload maps div-by-zero to 0), and every transparent texel has
        // premultiplied RGB exactly 0. Guard explicitly.
        const float a = px[3];
        if (a > 1e-6f)
        {
            px[0] /= a;
            px[1] /= a;
            px[2] /= a;
        }
        else
            px[0] = px[1] = px[2] = 0.f;
    });

    cv::Mat4b resized;
    resizedf.convertTo(resized, CV_8UC4, 255.); // saturate_cast clamps Lanczos overshoot

    const Vector2i ground = {
        (int)Math::round((float)((int)group.ground[0] - start[0]) * factor),
        (int)Math::round((float)((int)group.ground[1] - start[1]) * factor),
    };

    const Vector2ui dest_size_ = { (unsigned)dest_size.width, (unsigned)dest_size.height };

    arrayAppend(group.frames, {ground, atlas.offset(), dest_size_});
    atlas.add_entry(group.frames.back(), resized);
    return true;
}

[[nodiscard]]
bool load_directory(anim_group& group, options& opts, anim_atlas_& atlas)
{
    if (!group.mirror_from.isEmpty())
        return true;

    const auto input_dir = Path::join(opts.input_dir, group.name);

    if (!Path::exists(Path::join(input_dir, ".")))
    {
        Error{} << "error: can't open directory" << input_dir;
        return false;
    }

    unsigned max;
    for (max = 1; max <= 9999; max++)
    {
        char filename[9];
        sprintf(filename, "%04u.png", max);
        if (!Path::exists(Path::join(input_dir, filename)))
            break;
    }

    if (max == 1)
    {
        Error{} << "no files in directory" << input_dir << nospace("!");
        return false;
    }

    if (!opts.nframes)
        opts.nframes = max-1;
    else if (opts.nframes != max-1)
    {
        Error{} << "error: wrong frame count for direction" << group.name << ":"
                << max-1 << "should be" << opts.nframes;
        return false;
    }

    arrayReserve(group.frames, (usize)max-1);
    arrayResize(group.frames, 0);
    for (unsigned i = 1; i < max; i++)
    {
        char filename[9];
        sprintf(filename, "%04u.png", i);
        if (!load_file(group, opts, atlas, Path::join(input_dir, filename)))
            return false;
    }

    atlas.advance_row();

    return true;
}

using Corrade::Utility::Arguments;

struct arg_tuple
{
    options opts;
    Arguments args;
    bool ret;
};

arg_tuple parse_cmdline(int argc, const char* const* argv) noexcept
{
    Corrade::Utility::Arguments args{};
    args.addOption('o', "output").setHelp("output", "", "DIR")
        .addArgument("input.sexp")
        .addOption('W', "width", "")
        .addOption('H', "height", "")
        .addOption('F', "scale", "")
        .addOption('j', "threads", "0").setHelp("threads", "JPEG XL encoder threads, 0 for one per CPU thread", "N")
        .addOption("jxl-effort", "11").setHelp("jxl-effort", "JPEG XL encoder effort, 1 to 11", "N");

    args.parse(argc, argv);
    options opts;

    if (!args.value<StringView>("width").isEmpty())
        opts.scale = anim_scale::fixed{args.value<unsigned>("width"), true};
    else if (!args.value<StringView>("height").isEmpty())
        opts.scale = anim_scale::fixed{args.value<unsigned>("height"), false};
    else if (!args.value<StringView>("scale").isEmpty())
        opts.scale = anim_scale::ratio{args.value<float>("scale")};

    opts.num_threads = args.value<u32>("threads");
    opts.jxl_effort = args.value<u32>("jxl-effort");
    if (opts.jxl_effort < 1 || opts.jxl_effort > 11)
    {
        ERR << "fatal: --jxl-effort must be between 1 and 11";
        return { move(opts), move(args), false };
    }
    opts.input_file = Path::join(loader.startup_directory(), args.value<StringView>("input.sexp"));
    opts.input_dir = Path::path(opts.input_file);

    if (const auto output_dir = args.value<StringView>("output"); !output_dir.isEmpty())
        opts.output_dir = Path::join(loader.startup_directory(), output_dir);
    else
        opts.output_dir = opts.input_dir;

    return { move(opts), move(args), true };
}

[[nodiscard]] int usage(const Arguments& args) noexcept
{
    Error{Error::Flag::NoNewlineAtTheEnd} << args.usage();
    return EX_USAGE;
}

} // namespace

int main(int argc, char** argv)
{
    loader_::maybe_init_system();
    argv[0] = fix_argv0(argv[0]);
    auto [opts, args, opts_ok] = parse_cmdline(argc, argv);
    if (!opts_ok)
        return usage(args);

    anim_def anim_info;
    try
    {
        anim_info = lisp_helper::from_lisp<anim_def>(opts.input_file);
    }
    catch (const exception& e)
    {
        Error{} << "error:" << e.what();
        return EX_DATAERR;
    }

    if (!loader.check_atlas_name(anim_info.object_name))
    {
        Error{} << "error: atlas object name" << anim_info.object_name << "is invalid";
        return EX_DATAERR;
    }

    if (!anim_info.anim_name.isEmpty() && !loader.check_atlas_name(anim_info.anim_name))
    {
        Error{} << "error: atlas animation name" << anim_info.object_name << "is invalid";
        return EX_DATAERR;
    }

    opts.nframes = anim_info.nframes;
    if (opts.scale.type == anim_scale_type::invalid)
        opts.scale = anim_info.scale;
    anim_atlas_ atlas;

    for (anim_group& group : anim_info.groups)
        if (!load_directory(group, opts, atlas))
            return EX_DATAERR;

    if (!Path::make(opts.output_dir))
        return EX_CANTCREAT;

    const String base_name = !anim_info.anim_name.isEmpty()
                             ? anim_info.object_name + "-" + anim_info.anim_name
                             : anim_info.object_name;

    if (auto pathname = Path::join(opts.output_dir, (base_name + ".jxl")); !atlas.dump(pathname, opts.num_threads, opts.jxl_effort)) {
        auto errstr = error_string();
        ERR << "error: failed writing image to" << quoted(pathname) << errstr;
        return EX_CANTCREAT;
    }
    anim_info.pixel_size = Vector2ui(atlas.size());
    lisp_helper::to_lisp(anim_info, Path::join(opts.output_dir, (base_name + ".sexp")));

    return 0;
}
