#include "app.hpp"
#include "src/world.hpp"
#include "src/chunk.hpp"
#include "src/tile.hpp"
#include "src/critter.hpp"
#include "src/grid-pass.hpp"
#include "src/grid-cover.hpp"
#include "src/grid-object.hpp"
#include "src/grid-registry.hpp"

namespace floormat {
namespace {

// static_assert(!requires { ... }) is ill-formed outside a template when the expression is invalid
template<typename T, typename Arg> concept has_subscript = requires(T& t, Arg& a) { t[a]; };

template<typename T, typename U> constexpr inline bool same = std::is_same_v<T, U>;

using W = const world&;
using T = const const_tile_ref&;

static_assert(same<decltype(std::declval<W>().at(chunk_coords_{})), const chunk*>);
static_assert(same<decltype(std::declval<W>().neighbors(chunk_coords_{})), std::array<const chunk*, 8>>);
static_assert(has_subscript<world, chunk_coords_>);
static_assert(!has_subscript<const world, chunk_coords_>);
static_assert(same<decltype(std::declval<W>().find_object(object_id{})), const object*>);
static_assert(same<decltype(std::declval<W>().find_object<critter>(object_id{})), const critter*>);

static_assert(same<decltype(std::declval<T>().ground_atlas()), const ground_atlas*>);
static_assert(same<decltype(std::declval<T>().wall_north_atlas()), const wall_atlas*>);
static_assert(same<decltype(std::declval<T>().ground()), const_tile_image_ref>);
static_assert(same<decltype(std::declval<T>().wall_west()), const_wall_image_ref>);

static_assert(has_subscript<Pass::Pool, chunk>);
static_assert(!has_subscript<Pass::Pool, const chunk>);
static_assert(has_subscript<Grid::Cover::Pool, chunk>);
static_assert(!has_subscript<Grid::Cover::Pool, const chunk>);
static_assert(has_subscript<Grid::Object::Pool, chunk>);
static_assert(!has_subscript<Grid::Object::Pool, const chunk>);
static_assert(!has_subscript<const Pass::Pool, chunk>);
static_assert(!has_subscript<const Grid::Cover::Pool, chunk>);
static_assert(!has_subscript<const Grid::Object::Pool, chunk>);

static_assert(same<decltype(std::declval<const Grid::Object::Pool&>().pass_pool()), const Pass::Pool&>);
static_assert(same<decltype(std::declval<Grid::Object::Pool&>().pass_pool()), Pass::Pool&>);

template<typename R> concept has_pass_pool = requires(R& r, const Pass::Params& p) { r.pass_pool(p); };
template<typename R> concept has_object_pool = requires(R& r, const Grid::Object::Params& p) { r.object_pool(p); };
template<typename R> concept has_cover_pool = requires(R& r, const Grid::Cover::Params& p) { r.cover_pool(p); };

static_assert(has_pass_pool<Grid::GridRegistry>);
static_assert(has_object_pool<Grid::GridRegistry>);
static_assert(has_cover_pool<Grid::GridRegistry>);
static_assert(!has_pass_pool<const Grid::GridRegistry>);
static_assert(!has_object_pool<const Grid::GridRegistry>);
static_assert(!has_cover_pool<const Grid::GridRegistry>);

template<typename O> concept has_c = requires(O& o) { o.c; };

static_assert(same<decltype(std::declval<const object&>().chunk()), const chunk&>);
static_assert(same<decltype(std::declval<const object&>().world()), const world&>);
static_assert(!has_c<object>);
static_assert(!has_c<const object>);

static_assert(same<decltype(std::declval<const propagate_const<chunk*>&>().get()), const chunk*>);
static_assert(same<decltype(std::declval<propagate_const<chunk*>&>().get()), chunk*>);
static_assert(!std::is_copy_constructible_v<propagate_const<chunk*>>);
static_assert(!std::is_copy_assignable_v<propagate_const<chunk*>>);

template<typename O> concept has_parent = requires(O& o) { o.parent; };

static_assert(!has_parent<object>);

template<typename S> concept has_ptr = requires(S& s, const object& e) { s.ptr(e, 0uz); };

static_assert(has_ptr<object_storage>);
static_assert(!has_ptr<const object_storage>);

template<typename C> concept has_static_mesh = requires(C& c) { c.scenery_static_mesh; };

static_assert(!has_static_mesh<chunk>);
static_assert(!has_static_mesh<const chunk>);

template<typename C> concept has_pool_find = requires(const Grid::detail::PoolBase& p, C& c) { p.find(c); };

static_assert(has_pool_find<chunk>);
static_assert(has_pool_find<const chunk>);
static_assert(same<decltype(std::declval<const Grid::detail::PoolBase&>().find(std::declval<const chunk&>())),
                   const Grid::detail::GridBase*>);
static_assert(same<decltype(std::declval<const Grid::detail::PoolBase&>().find(std::declval<chunk&>())),
                   Grid::detail::GridBase*>);

} // namespace
} // namespace floormat
