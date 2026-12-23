#include "app.hpp"
#include "serialize/ground-atlas.hpp"
#include "serialize/wall-atlas.hpp"
#include "serialize/magnum-vector.hpp"
#include "serialize/json-helper.hpp"
#include "serialize/tile.hpp"
#include "compat/assert.hpp"
#include "compat/exception.inl"
#include "compat/path.hpp"
#include "src/global-coords.hpp"
#include "src/ground-atlas.hpp"
#include "src/world.hpp"
#include "loader/ground-cell.hpp"
#include "loader/loader.hpp"
#include "loader/wall-cell.hpp"
#include "compat/slab-allocator.inl"
#include <cr/StringView.h>
#include <nlohmann/json.hpp>

namespace floormat {

void Test::test_json() // NOLINT(readability-convert-member-functions-to-static)
{
    fm_assert(Path::exists(Path::join(loader.TEMP_PATH, "CMakeCache.txt")));
    const auto output_dir = Path::join(loader.TEMP_PATH, "test/."_s);
    {
        Magnum::Math::Vector<2, int> v2i_1{1, 2};
        Vector2i v2i_2{2, 3};
        json_helper::to_json(v2i_1, Path::join(output_dir, "vec2i_1.json"));
        json_helper::to_json(v2i_2, Path::join(output_dir, "vec2i_2.json"));
    }
    {
        volatile float zero = 0;
        Magnum::Math::Vector3 vec{0.f/zero, -1.f/zero, 123.f};
        json_helper::to_json(vec, Path::join(output_dir, "vec3_inf.json"));
    }
    {
        const auto c = chunk_coords_{-3, 4, chunk_z_max};
        const nlohmann_json j = c;
        fm_assert(j.get<chunk_coords_>() == c);
        bool caught = false;
        try
        {
            (void)nlohmann_json{{"x", 0}, {"y", 0}, {"z", chunk_z_max + 1}}.get<chunk_coords_>();
        }
        catch (const floormat::exception&)
        {
            caught = true;
        }
        fm_assert(caught);
    }
    {
        const auto expect_throw = [](auto&& fn) {
            bool caught = false;
            try { fn(); }
            catch (const floormat::exception&) { caught = true; }
            fm_assert(caught);
        };
        const auto g = global_coords{chunk_coords_{-3, 4, chunk_z_min}, local_coords{15, 0}};
        const nlohmann_json j = g;
        fm_assert(j.get<global_coords>() == g);
        expect_throw([] {
            auto j = nlohmann_json::parse(R"([{"x":0,"y":0},{"x":0,"y":0},0])");
            j[2] = chunk_z_max + 1;
            (void)j.get<global_coords>();
        });
        expect_throw([] { (void)nlohmann_json{{"x", chunk_xy_min - 1}, {"y", 0}, {"z", 0}}.get<chunk_coords_>(); });
        const auto g2 = global_coords{chunk_coords_{chunk_xy_min, chunk_xy_max, chunk_z_max}, local_coords{0, 15}};
        fm_assert(nlohmann_json(g2).get<global_coords>() == g2);
        expect_throw([] { (void)nlohmann_json{{"x", 16}, {"y", 0}}.get<local_coords>(); });
    }
}

void Test::test_json2()
{
    fm_assert(Path::exists(Path::join(loader.TEMP_PATH, "CMakeCache.txt")));
    const auto output_dir = Path::join(loader.TEMP_PATH, "test/."_s);
    auto atlas1 = loader.invalid_ground_atlas().atlas;
    json_helper::to_json(atlas1, Path::join(output_dir, "atlas1.json"));
    auto atlas2 = loader.invalid_wall_atlas().atlas;
    atlas2->serialize(Path::join(output_dir, "atlas2.json"));
}

void Test::test_json3()
{
    fm_assert(Path::exists(Path::join(loader.TEMP_PATH, "CMakeCache.txt")));
    const auto output_dir = Path::join(loader.TEMP_PATH, "test/."_s);
    auto atlas3 = loader.ground_atlas("metal1");
    json_helper::to_json(atlas3, Path::join(output_dir, "atlas3.json"));
    auto atlas4 = loader.wall_atlas("empty");
    atlas4->serialize(Path::join(output_dir, "atlas4.json"));
}

} // namespace floormat
