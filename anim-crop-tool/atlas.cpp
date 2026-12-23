#include "atlas.hpp"
#include "src/anim.hpp"
#include "jxl-encoder/encode-jxl.hpp"
#include "compat/path.hpp"
#include "compat/assert.hpp" // must go below opencv headers

namespace floormat::Serialize {

void anim_atlas_row::add_entry(anim_frame& frame, const cv::Mat4b& mat)
{
    frame.offset = { xpos, ypos };
    frame.size = { (unsigned)mat.cols, (unsigned)mat.rows };

    fm_assert(mat.rows > 0 && mat.cols > 0);
    data.push_back({ mat, frame.offset, frame.size });
    xpos += (unsigned)mat.cols;
    max_height = std::max((unsigned)mat.rows, max_height);
}

void anim_atlas_::add_entry(anim_frame& frame, const cv::Mat4b& mat) { rows.back().add_entry(frame, mat); }

void anim_atlas_::advance_row()
{
    auto& row = rows.back();
    if (row.data.empty())
        return;
    fm_assert(row.xpos > 0);
    fm_assert(row.max_height > 0);
    ypos += row.max_height;
    maxx = std::max(row.xpos, maxx);
    rows.push_back({ {}, 0, 0, ypos });
}

Magnum::Vector2ui anim_atlas_::offset() const noexcept
{
    const auto& row = rows.back();
    return { row.xpos, row.ypos };
}

Magnum::Vector2ui anim_atlas_::size() const noexcept
{
    const anim_atlas_row& row = rows.back();
    // prevent accidentally writing out of bounds by forgetting to call
    // anim_atlas::advance_row() one last time prior to anim_atlas::size()
    return { std::max(maxx, row.xpos), ypos + row.max_height };
}

bool anim_atlas_::dump(StringView filename, u32 num_threads, u32 jxl_effort) const
{
    fm_assert(filename.hasSuffix(".jxl"_s));
    auto sz = size();
    cv::Mat4b mat((int)sz[1], (int)sz[0]);
    mat.setTo(0);

    for (const anim_atlas_row& row : rows)
        for (const anim_atlas_entry& x : row.data)
        {
            cv::Rect roi = { (int)x.offset[0], (int)x.offset[1], (int)x.size[0], (int)x.size[1] };
            x.mat.copyTo(mat(roi));
        }

    const auto data = encode_jxl(mat, num_threads, jxl_effort);
    return data && Path::write(filename, *data);
}

} // namespace floormat::Serialize
