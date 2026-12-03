#include "world.hpp"
#include "chunk.hpp"
#include "object-storage.inl"
#include "chunk-table.hpp"
#include "object.hpp"
#include "critter.hpp"
#include "scenery.hpp"
#include "scenery-proto.hpp"
#include "light.hpp"
#include "hole.hpp"
#include "grid.hpp"
#include "grid-order.hpp"
#include "search-astar.hpp"
#include "update-world.hpp"
#include "compat/nanosecond.inl"
#include "compat/borrowed-ptr.inl"
#include "compat/debug.hpp"
#include "compat/exception.hpp"
#include "compat/overloaded.hpp"
#include "compat/thread-pool.hpp"
#include <cr/GrowableArray.h>
#include <mg/Functions.h>
#include <array>
#include <utility>

using namespace floormat;

namespace floormat {

template class basic_bptr<world::unique_id, non_atomic_refcount>;

world::world() : _unique_id{InPlace}
{
    arrayAppend(_thread_order_buffers, InPlaceInit);
    arrayReserve(arrayAppend(_thread_grid_orders, InPlaceInit), 16);
    arrayReserve(_thinking_critters, 16);
    arrayReserve(_pass_modified_chunks, 16);
    arrayReserve(_rtree_entries_of_changed_object, 16);
}

world::world(world&& w) noexcept :
    _chunk_table{move(w._chunk_table)},
    _objects{move(w._objects)},
    _head{w._head},
    _tail{w._tail},
    _thread_pool{w._thread_pool},
    _grid_registry{w._grid_registry},
    _unique_id{move(w._unique_id)},
    _object_counter{w._object_counter},
    _current_frame{w._current_frame},
    _game_time{w._game_time},
    _pass_gen{w._pass_gen},
    _frame_order_list{move(w._frame_order_list)},
    _thread_order_buffers{move(w._thread_order_buffers)},
    _thread_grid_orders{move(w._thread_grid_orders)},
    _thread_astars{move(w._thread_astars)},
    _thinking_critters{move(w._thinking_critters)},
    _pass_modified_chunks{move(w._pass_modified_chunks)},
    _rtree_entries_of_changed_object{move(w._rtree_entries_of_changed_object)},
    _running_job_kind{w._running_job_kind},
    _teardown{w._teardown},
    _script_initialized{w._script_initialized},
    _script_finalized{w._script_finalized},
    _check_objects_each_frame{w._check_objects_each_frame}
{
    fm_assert(!is_thread_pool_running());
    w._head = nullptr;
    w._tail = nullptr;
    w._thread_pool = nullptr;
    w._grid_registry = nullptr;
    w._running_job_kind = job_kind::make_critters_think;
    w._object_counter = 0;
    w._script_initialized = false;
    w._script_finalized = false;
    for (auto& c : chunks())
        c._world = this;
}

world& world::operator=(world&& w) noexcept
{
    fm_debug_assert(&w != this);
    fm_assert(!w._script_initialized);
    fm_assert(!w._script_finalized);
    fm_assert(!_script_initialized || _script_finalized);
    _script_initialized = false;
    _script_finalized = false;
    fm_assert(!w._teardown);
    fm_assert(!_teardown);
    fm_assert(w._unique_id);
    fm_assert(!is_thread_pool_running());
    fm_assert(!w.is_thread_pool_running());

    for (auto& c : chunks())
        c.on_teardown();
    // suppress unregister; _chunk_table is replaced wholesale below
    _teardown = true;
    _objects = move(w._objects);
    while (_head)
    {
        chunk* next = _head->_next;
        delete _head;
        _head = next;
    }
    _tail = nullptr;
    _teardown = false;

    _chunk_table = move(w._chunk_table);
    _head = w._head;
    _tail = w._tail;
    _thread_pool = w._thread_pool;
    _grid_registry = w._grid_registry;
    _running_job_kind = w._running_job_kind;
    w._head = nullptr;
    w._tail = nullptr;
    w._thread_pool = nullptr;
    w._grid_registry = nullptr;
    w._running_job_kind = job_kind::make_critters_think;
    for (auto& c : chunks())
        c._world = this;

    _unique_id = move(w._unique_id);
    fm_debug_assert(_unique_id);
    fm_debug_assert(w._unique_id == nullptr);
    _object_counter = w._object_counter;
    w._object_counter = 0;
    _current_frame = w._current_frame;
    _game_time = w._game_time;
    _pass_gen = Math::max(_pass_gen, w._pass_gen);
    _frame_order_list = move(w._frame_order_list);
    // Array's move assignment swaps. std::exchange() leaves w's arrays empty.
    _thread_order_buffers = std::exchange(w._thread_order_buffers, {});
    _thread_grid_orders = std::exchange(w._thread_grid_orders, {});
    _thread_astars = std::exchange(w._thread_astars, {});
    _thinking_critters = std::exchange(w._thinking_critters, {});
    _pass_modified_chunks = std::exchange(w._pass_modified_chunks, {});
    _rtree_entries_of_changed_object = std::exchange(w._rtree_entries_of_changed_object, {});
    _check_objects_each_frame = w._check_objects_each_frame;
    return *this;
}

world::~world() noexcept
{
    fm_assert(_script_finalized || !_script_initialized);
    if (!_unique_id) // moved from
        return;
    fm_assert(!is_thread_pool_running());
    for (auto& c : chunks())
        c.on_teardown();
    _teardown = true;
    _objects.clear();
    chunk* c = _head;
    while (c)
    {
        chunk* next = c->_next;
        delete c;
        c = next;
    }
    _head = nullptr;
    _tail = nullptr;
}

bool world::unique_id::operator==(const unique_id& other) const { return this == &other; }

chunk& world::operator[](chunk_coords_ coord) noexcept
{
    if (auto* c = _chunk_table.chunk_at(coord))
        return *c;
    else
        return make_chunk_(coord);
}

CORRADE_NEVER_INLINE chunk& world::make_chunk_(chunk_coords_ coord)
{
    fm_assert(!is_thread_pool_running());
    return *new chunk(*this, coord);
}

chunk* world::at(chunk_coords_ c) noexcept
{
    return _chunk_table.chunk_at(c);
}

const chunk* world::at(chunk_coords_ c) const noexcept
{
    return _chunk_table.chunk_at(c);
}

bool world::contains(chunk_coords_ c) const noexcept
{
    return _chunk_table.chunk_at(c) != nullptr;
}

void world::clear()
{
    fm_assert(!_teardown);
    fm_assert(!is_thread_pool_running());
    // ~object dereferences its chunk; drop the table's refs before chunks are deleted
    _objects.clear();
    while (_head)
    {
        chunk* next = _head->_next;
        delete _head;
        _head = next;
    }
    _tail = nullptr;
    _object_counter = object_counter_init;
}

void world::collect(bool force, bool quiet)
{
    fm_assert(!is_thread_pool_running());
    usize len0 = 0, deleted = 0;
    chunk* c = _head;
    while (c)
    {
        len0++;
        chunk* next = c->_next;
        if (c->empty(force))
        {
            // max_pass_gen() skips a missing chunk, so deleting one moves the stamps of the chunks around it.
            const auto coord = c->coord();
            delete c;
            for (auto dy = -2; dy <= 2; dy++)
                for (auto dx = -2; dx <= 2; dx++)
                    if (auto* nb = dx || dy ? at(coord + Vector2i{dx, dy}) : nullptr)
                        nb->_pass_gen_without_marking_grids = next_pass_gen();
            Grid::detail::mark_grids_stale(*this, coord);
            deleted++;
        }
        c = next;
    }
    chunk_table_prepare_frame();
    if (!quiet && deleted > 1)
        fm_debug("world: collected %zu/%zu chunks", deleted, len0);
}

usize world::size() const noexcept
{
    usize n = 0;
    for (const chunk* c = _head; c; c = c->_next)
        n++;
    return n;
}

template<typename Chunk>
world::chunks_iterator<Chunk>& world::chunks_iterator<Chunk>::operator++() noexcept
{
    _cur = _cur->_next;
    return *this;
}

template <typename Chunk> Chunk& world::chunks_iterator<Chunk>::operator*() const noexcept { return *_cur; }

template <typename Chunk>
bool world::chunks_iterator<Chunk>::operator==(const chunks_iterator& o) const noexcept { return _cur == o._cur; }

template<typename Chunk>
world::chunks_iterator<Chunk> world::chunks_range<Chunk>::begin() const noexcept
{
    chunks_iterator<Chunk> it;
    it._cur = _head_;
    return it;
}

template class world::chunks_iterator<chunk>;
template class world::chunks_iterator<const chunk>;
template class world::chunks_range<chunk>;
template class world::chunks_range<const chunk>;

world::chunks_range<chunk> world::chunks() noexcept { return {_head}; }
world::chunks_range<const chunk> world::chunks() const noexcept { return {_head}; }

void world::do_make_object(const bptr<object>& e, global_coords pos, bool sorted)
{
    fm_assert(!is_thread_pool_running());
    fm_debug_assert(e);
    fm_debug_assert(e->id != 0);
    fm_assert(!(e->id >> object_table::key_bits));
    fm_debug_assert(pos.chunk3() == e->chunk().coord());
    fm_debug_assert(_unique_id && e->world()._unique_id == _unique_id);
    fm_assert(e->type() != object_type::none);
    const_cast<global_coords&>(e->coord) = pos;
    if (!_objects.insert(e->id, e)) [[unlikely]]
        fm_throw("object already initialized id:{}", e->id);
    if (sorted)
        e->chunk().add_object(e);
    else
        e->chunk().add_object_unsorted(e);
    // init_scripts() calls init_script() on objects made before it
    if (_script_initialized && !_script_finalized) [[unlikely]]
        e->init_script(e);
}

void world::erase_object(object_id id, const object* self)
{
    fm_assert(!is_thread_pool_running());
    fm_debug_assert(id != 0);
    const auto* s = _objects.find(id);
    fm_debug_assert(s);
    // a failed do_make_object() dies with the entry still owned by the original object;
    // under bptr::destroy() our own entry already reads null
    if (s && (!*s || &**s == self))
        (void)_objects.erase(id);
}

const bptr<object>* world::find_object_(object_id id) const
{
    const auto* s = _objects.find(id);
    if (!s || !*s)
        return nullptr;
    fm_debug_assert(&(*s)->world() == this);
    return s;
}

void world::set_object_counter(object_id value)
{
    fm_assert(!is_thread_pool_running());
    fm_assert(value >= _object_counter);
    _object_counter = value;
}

void world::throw_on_wrong_object_type(object_id id, object_type actual, object_type expected)
{
    fm_throw("object {} has wrong object type {}, should be {}", id, (usize)actual, (usize)expected);
}

void world::throw_on_wrong_scenery_type(object_id id, scenery_type actual, scenery_type expected)
{
    fm_throw("object {} has wrong scenery type {}, should be {}", id, (usize)actual, (usize)expected);
}

void world::throw_on_empty_scenery_proto(object_id id, global_coords pos, Vector2b offset)
{
    ERR << "scenery_proto subtype not set" << cat("id:", id) << cat("pos:", point{pos, offset});
    auto ch = Vector3i(pos.chunk3());
    auto t = Vector2i(pos.local());
    fm_throw("scenery_proto subtype not set! id:{} chunk:{}x{}x{} tile:{}x{}",
             id, ch.x(), ch.y(), ch.z(), t.x(), t.y());
}

std::array<chunk*, 8> world::neighbors(chunk_coords_ coord)
{
    return _chunk_table.neighbors(coord);
}

std::array<const chunk*, 8> world::neighbors(chunk_coords_ coord) const
{
    return _chunk_table.neighbors(coord);
}

bool world::has_chunks_at_z(i8 z) const noexcept
{
    return _chunk_table.has_chunks_at_z(z);
}

void world::chunk_table_prepare_frame()
{
#ifndef FM_NO_DEBUG3
    _chunk_table.check_in_sync(*this);
    if (_check_objects_each_frame)
        check_objects_in_sync();
#endif
}

void world::check_objects_in_sync() const
{
#ifndef FM_NO_DEBUG3
    // the count catches an object that chunk::remove_object() left in no chunk
    u64 count = 0;
    for (const auto& c : chunks())
        for (const object& e : c.objects())
        {
            const auto* s = _objects.find(e.id);
            fm_assert(s && *s && &**s == &e);
            fm_assert(&e.chunk() == &c);
            count++;
        }
    fm_assert(count == _objects.size());
#endif
}

void world::set_check_objects_each_frame(bool value) { _check_objects_each_frame = value; }

void world::register_chunk(chunk* c) noexcept
{
    fm_debug_assert(c->_prev == nullptr && c->_next == nullptr);
    _chunk_table.update_slot(c->_coord, c);
    c->_prev = _tail;
    if (_tail)
        _tail->_next = c;
    else
        _head = c;
    _tail = c;
}

void world::unregister_chunk(chunk* c) noexcept
{
    if (_teardown)
        return;
    _chunk_table.update_slot(c->_coord, nullptr);
    if (c->_prev)
        c->_prev->_next = c->_next;
    else
        _head = c->_next;
    if (c->_next)
        c->_next->_prev = c->_prev;
    else
        _tail = c->_prev;
    c->_prev = nullptr;
    c->_next = nullptr;
}

critter_proto world::make_player_proto()
{
    critter_proto cproto;
    cproto.name = "Player"_s;
    cproto.speed = 10;
    cproto.playable = true;
    return cproto;
}

bool world::is_teardown() const { return _teardown; }
object_id world::object_counter() const { return _object_counter; }
object_id world::make_id()
{
    fm_assert(!is_thread_pool_running());
    return ++_object_counter;
}

void world::init_scripts()
{
    fm_assert(!is_thread_pool_running());
    fm_assert(!_script_initialized);
    _script_initialized = true;
    for (auto& c : chunks())
        for (const auto& obj : c.objects())
            obj->init_script(obj);
}

void world::finish_scripts()
{
    fm_assert(!is_thread_pool_running());
    fm_assert(_script_initialized);
    fm_assert(!_script_finalized);
    _script_finalized = true;

    for (auto& c : chunks())
        for (const auto& obj : c.objects())
            obj->destroy_script_pre(obj, script_destroy_reason::quit);
    for (auto& c : chunks())
        for (const auto& obj : c.objects())
            obj->destroy_script_post();
}

struct world::script_status world::script_status() const
{
    return { _script_initialized, _script_finalized };
}

bptr<critter> world::ensure_player_character(object_id& id)
{
    return ensure_player_character(id, make_player_proto());
}

u64 world::frame_no() const { return _current_frame; }

u64 world::increment_frame_no()
{
    fm_assert(!is_thread_pool_running());
    return _current_frame++;
}

Ns world::game_time() const { return _game_time; }

void world::advance_game_time(Ns dt)
{
    fm_assert(!is_thread_pool_running());
    _game_time += dt;
}

order_buffer& world::frame_order_buffer() { return _thread_order_buffers[0]; }
order_list& world::frame_order_list() { return _frame_order_list; }

u64 world::next_pass_gen() noexcept
{
    fm_assert(!is_thread_pool_running());
    return ++_pass_gen;
}

u64 world::pass_gen() const noexcept { return _pass_gen; }

void world::remake_thread_astars()
{
    arrayClear(_thread_astars);
    if (_thread_pool && _grid_registry)
    {
        const auto num_threads = _thread_pool->num_threads();
        arrayReserve(_thread_astars, num_threads);
        for (auto i = 0u; i < num_threads; i++)
            arrayAppend(_thread_astars, InPlaceInit, InPlaceInit, *_grid_registry);
    }
}

void world::set_thread_pool(ThreadPool* pool) noexcept
{
    fm_assert(!is_thread_pool_running());
    fm_assert(!pool || !pool->is_running());
    for (const auto& buffer : _thread_order_buffers)
        fm_assert(buffer.empty());
    // grid_orders() may still hold the last frame's, which the next frame runs.
    for (auto i = 1u; i < (u32)_thread_grid_orders.size(); i++)
        fm_assert(_thread_grid_orders[i].isEmpty());
    _thread_pool = pool;
    const auto num_threads = pool ? pool->num_threads() : 1u;
    const auto old_num_threads = (u32)_thread_grid_orders.size();
    arrayResize(_thread_order_buffers, num_threads);
    arrayResize(_thread_grid_orders, num_threads);
    for (auto i = old_num_threads; i < num_threads; i++)
        arrayReserve(_thread_grid_orders[i], 16);
    remake_thread_astars();
}

ThreadPool* world::thread_pool() const noexcept { return _thread_pool; }
bool world::is_thread_pool_running() const noexcept { return _thread_pool && _thread_pool->is_running(); }
job_kind world::running_job_kind() const noexcept { return _running_job_kind; }

void world::set_running_job_kind(job_kind kind) noexcept
{
    fm_assert(!is_thread_pool_running());
    _running_job_kind = kind;
}

void world::set_grid_registry(Grid::GridRegistry* reg) noexcept
{
    fm_assert(!is_thread_pool_running());
    for (const auto& buffer : _thread_order_buffers)
        fm_assert(buffer.empty());
    // grid_orders() may still hold the last frame's, which the next frame runs.
    for (auto i = 1u; i < (u32)_thread_grid_orders.size(); i++)
        fm_assert(_thread_grid_orders[i].isEmpty());
    _grid_registry = reg;
    remake_thread_astars();
}

Grid::GridRegistry* world::grid_registry() noexcept { return _grid_registry; }
const Grid::GridRegistry* world::grid_registry() const noexcept { return _grid_registry; }
Array<grid_order>& world::grid_orders() { return _thread_grid_orders[0]; }

struct think_context world::think_context(u32 worker_index)
{
    fm_assert(worker_index < _thread_order_buffers.size());
    auto* A = _thread_astars.isEmpty() ? nullptr : &*_thread_astars[worker_index];
    return { _thread_order_buffers[worker_index], _thread_grid_orders[worker_index], A };
}

ArrayView<const order_buffer> world::order_buffers() const { return _thread_order_buffers; }
Array<thinking_critter>& world::thinking_critters() { return _thinking_critters; }

void world::ensure_passability()
{
    for (auto& c : chunks())
    {
        fm_assert(c._objects._sorted);
        if (c.is_passability_modified())
            arrayAppend(_pass_modified_chunks, &c);
    }
    const auto num_chunks = (u32)_pass_modified_chunks.size();
    if (!_thread_pool || num_chunks < 2)
    {
        for (auto* c : _pass_modified_chunks)
            c->ensure_passability();
    }
    else
    {
        set_running_job_kind(job_kind::rebuild_rtrees);
        const auto grain_size = _thread_pool->default_grain_size(num_chunks);
        _thread_pool->parallel_for(num_chunks, grain_size, [this](u32 begin, u32 end, u32) {
            for (auto i = begin; i < end; i++)
                _pass_modified_chunks[i]->ensure_passability();
        });
        set_running_job_kind(job_kind::make_critters_think);
    }
    arrayClear(_pass_modified_chunks);
}

u64 world::max_pass_gen(chunk_coords_ ch, u32 radius) const noexcept
{
    const auto n = (int)radius;
    u64 gen = 0;
    for (auto y = -n; y <= n; y++)
        for (auto x = -n; x <= n; x++)
            if (const auto* c = at(ch + Vector2i{x, y}))
                gen = Math::max(gen, Math::max(c->pass_gen(), c->pass_gen_without_marking_grids()));
    return gen;
}

u64 world::max_collider_gen(chunk_coords_ ch, u32 radius) const noexcept
{
    const auto n = (int)radius;
    u64 gen = 0;
    for (auto y = -n; y <= n; y++)
        for (auto x = -n; x <= n; x++)
            if (const auto* c = at(ch + Vector2i{x, y}))
                gen = Math::max(Math::max(gen, c->pass_gen()),
                                Math::max(c->pass_gen_without_marking_grids(), c->objects_gen()));
    return gen;
}

bptr<critter> world::ensure_player_character(object_id& id_, critter_proto p)
{
    if (id_)
    {
        if (auto C = find_object(id_); C && C->type() == object_type::critter)
        {
            auto ptr = static_pointer_cast<critter>(C);
            return {ptr};
        }
    }
    id_ = 0;

    auto id = (object_id)-1;

    for (auto& c : chunks())
        for (const critter& C : c.objects().list<critter>())
            if (C.playable && C.id < id)
                id = C.id;

    bptr<critter> ret;

    if (id != (object_id)-1)
    {
        id_ = id;
        ret = find_object<critter>(id);
    }
    else
    {
        p.playable = true;
        ret = make_object<critter>(make_id(), global_coords{}, move(p));
        id_ = ret->id;
    }
    fm_debug_assert(ret);
    return ret;
}

template<typename T>
bptr<T> world::find_object(object_id id)
{
    static_assert(std::is_base_of_v<object, T>);
    if (const bptr<object>* s = find_object_(id); !s)
        return {};
    else if constexpr(std::is_same_v<T, object>)
        return *s;
    else if ((*s)->type() != object_type_<T>::value) [[unlikely]]
        throw_on_wrong_object_type(id, (*s)->type(), object_type_<T>::value);
    else
        return static_pointer_cast<T>(*s);
}

template<typename T>
const T* world::find_object(object_id id) const
{
    static_assert(std::is_base_of_v<object, T>);
    if (const bptr<object>* s = find_object_(id); !s)
        return nullptr;
    else if constexpr(std::is_same_v<T, object>)
        return &**s;
    else if ((*s)->type() != object_type_<T>::value) [[unlikely]]
        throw_on_wrong_object_type(id, (*s)->type(), object_type_<T>::value);
    else
        return static_cast<const T*>(&**s);
}

template<typename T>
requires is_strict_base_of<scenery, T>
bptr<T> world::find_object(object_id id)
{
    if (auto ptr = find_object<scenery>(id); !ptr)
        return {};
    else if (ptr->scenery_type() != scenery_type_<T>::value) [[unlikely]]
        throw_on_wrong_scenery_type(id, ptr->scenery_type(), scenery_type_<T>::value);
    else
        return static_pointer_cast<T>(move(ptr));
}

template<typename T>
requires is_strict_base_of<scenery, T>
const T* world::find_object(object_id id) const
{
    if (const scenery* ptr = find_object<scenery>(id); !ptr)
        return nullptr;
    else if (ptr->scenery_type() != scenery_type_<T>::value) [[unlikely]]
        throw_on_wrong_scenery_type(id, ptr->scenery_type(), scenery_type_<T>::value);
    else
        return static_cast<const T*>(ptr);
}

template bptr<object>  world::find_object<object>(object_id id);
template bptr<critter> world::find_object<critter>(object_id id);
template bptr<scenery> world::find_object<scenery>(object_id id);
template bptr<light>   world::find_object<light>(object_id id);
template bptr<hole>   world::find_object<hole>(object_id id);
template bptr<generic_scenery> world::find_object<generic_scenery>(object_id id);
template bptr<door_scenery> world::find_object<door_scenery>(object_id id);

template const object*  world::find_object<object>(object_id id) const;
template const critter* world::find_object<critter>(object_id id) const;
template const scenery* world::find_object<scenery>(object_id id) const;
template const light*   world::find_object<light>(object_id id) const;
template const hole*   world::find_object<hole>(object_id id) const;
template const generic_scenery* world::find_object<generic_scenery>(object_id id) const;
template const door_scenery* world::find_object<door_scenery>(object_id id) const;

template<bool sorted>
bptr<scenery> world::make_scenery(object_id id, global_coords pos, scenery_proto&& proto)
{
    using type = bptr<scenery>;

    return swl::visit(overloaded {
        [&](swl::monostate) -> type {
            throw_on_empty_scenery_proto(id, pos, proto.offset);
        },
        [&](generic_scenery_proto&& p) -> type {
            return make_object<generic_scenery, sorted>(id, pos, move(p), move(proto));
        },
        [&](door_scenery_proto&& p) -> type {
            return make_object<door_scenery, sorted>(id, pos, move(p), move(proto));
        },
    }, move(proto.subtype));
}

template bptr<scenery> world::make_scenery<false>(object_id id, global_coords pos, scenery_proto&& proto);
template bptr<scenery> world::make_scenery<true>(object_id id, global_coords pos, scenery_proto&& proto);

} // namespace floormat
