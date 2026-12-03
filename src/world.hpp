#pragma once
#include "compat/base-of.hpp"
#include "compat/borrowed-ptr.h"
#include "chunk.hpp"
#include "chunk-table.hpp"
#include "object-table.hpp"
#include "global-coords.hpp"
#include "object-type.hpp"
#include "scenery-type.hpp"
#include "order-list.hpp"
#include "compat/nanosecond.hpp"
#include "loader/policy.hpp"
#include <array>
#include <cr/Pointer.h>

namespace floormat {

struct object;
struct critter;
struct critter_proto;
struct scenery;
struct scenery_proto;
struct grid_order;
struct thinking_critter;
class astar;
class ThreadPool;
namespace Grid { class GridRegistry; }
namespace Grid::detail { struct rtree_entry; }

// What the jobs of a running world::thread_pool() may write.
enum class job_kind : u8
{
    make_critters_think, // They write nothing in the world.
    rebuild_rtrees,      // Each writes its own chunk's two R-trees and _pass_modified.
    build_grids,         // Each writes one pass or object grid and the run scratch of its thread.
    fill_cover_octants,  // Each writes one cover grid and the grid's entry in GridRegistry's list.
};

class world final
{
    struct unique_id : bptr_base
    {
        bool operator==(const unique_id& other) const;
    };

    detail::chunk_table _chunk_table;
    object_table _objects;
    chunk* _head = nullptr;
    chunk* _tail = nullptr;
    ThreadPool* _thread_pool = nullptr;
    Grid::GridRegistry* _grid_registry = nullptr;

    bptr<unique_id> _unique_id;
    object_id _object_counter = object_counter_init;
    u64 _current_frame = 1; // zero is special for struct object
    Ns _game_time{};
    u64 _pass_gen = 0;
    order_list _frame_order_list;
    // The next three are indexed by a parallel_for() job's worker_index.
    Array<order_buffer> _thread_order_buffers;
    Array<Array<grid_order>> _thread_grid_orders;
    // astar isn't movable.
    Array<Pointer<astar>> _thread_astars;
    Array<thinking_critter> _thinking_critters;
    // Empty outside ensure_passability().
    Array<chunk*> _pass_modified_chunks;
    Array<Grid::detail::rtree_entry> _rtree_entries_of_changed_object;
    job_kind _running_job_kind = job_kind::make_critters_think;
    bool _teardown : 1 = false;
    bool _script_initialized : 1 = false;
    bool _script_finalized : 1 = false;
    bool _check_objects_each_frame : 1 = true;

    void do_make_object(const bptr<object>& e, global_coords pos, bool sorted); // todo replace 2nd arg with chunk&
    void erase_object(object_id id, const object* self);
    const bptr<object>* find_object_(object_id id) const;

    void register_chunk(chunk* c) noexcept;
    void unregister_chunk(chunk* c) noexcept;
    chunk& make_chunk_(chunk_coords_ coord);
    void remake_thread_astars();
    /// Allocate the next stamp for chunk::_pass_gen, _objects_gen or _pass_gen_without_marking_grids. Monotonic,
    /// so a chunk reused at a recycled address can't collide (ABA).
    u64 next_pass_gen() noexcept;

    [[noreturn]] static void throw_on_wrong_object_type(object_id id, object_type actual, object_type expected);
    [[noreturn]] static void throw_on_wrong_scenery_type(object_id id, scenery_type actual, scenery_type expected);
    [[noreturn]] static void throw_on_empty_scenery_proto(object_id id, global_coords pos, Vector2b offset);

    friend struct object;
    friend class chunk;

public:
    static constexpr object_id object_counter_init = 1024;

    explicit world();
    ~world() noexcept;

    chunk& operator[](chunk_coords_ c) noexcept;
    chunk* at(chunk_coords_ c) noexcept;
    const chunk* at(chunk_coords_ c) const noexcept;
    bool contains(chunk_coords_ c) const noexcept;
    void clear();
    void collect(bool force = false, bool quiet = false);
    usize size() const noexcept;

    template<typename Chunk>
    class chunks_iterator
    {
        Chunk* _cur = nullptr;
        friend class world;
    public:
        chunks_iterator() noexcept = default;
        chunks_iterator& operator++() noexcept;
        Chunk& operator*() const noexcept;
        bool operator==(const chunks_iterator& o) const noexcept;
    };

    template<typename Chunk>
    class chunks_range
    {
        Chunk* _head_ = nullptr;
        friend class world;
        chunks_range(Chunk* h) noexcept : _head_{h} {}
    public:
        chunks_iterator<Chunk> begin() const noexcept;
        chunks_iterator<Chunk> end() const noexcept { return {}; }
    };

    chunks_range<chunk> chunks() noexcept;
    chunks_range<const chunk> chunks() const noexcept;

    void serialize(StringView filename);
    static class world deserialize(StringView filename, loader_policy asset_policy) noexcept(false);
    static void deserialize_old(world& w, ArrayView<const char> buf, u16 proto,
                                loader_policy asset_policy) noexcept(false);
    u64 frame_no() const;
    u64 increment_frame_no();
    Ns game_time() const;
    void advance_game_time(Ns dt);
    // Both are empty between frames. update_world() and critter::update() fill and clear them.
    order_buffer& frame_order_buffer();
    order_list& frame_order_list();
    u64 pass_gen() const noexcept;
    /// @return The largest chunk::pass_gen() or pass_gen_without_marking_grids() within @p radius chunks of @p ch
    /// on each axis. Ignores objects_gen().
    u64 max_pass_gen(chunk_coords_ ch, u32 radius) const noexcept;
    /// @return As max_pass_gen(), counting chunk::objects_gen() too: each change to what blocks a shot or a path.
    u64 max_collider_gen(chunk_coords_ ch, u32 radius) const noexcept;

    // The pool whose jobs read this world, or null. It must outlive the world or be replaced by null first.
    // Invalidates references taken from frame_order_buffer(), grid_orders() and think_context().
    void set_thread_pool(ThreadPool* pool) noexcept;
    ThreadPool* thread_pool() const noexcept;
    // True while thread_pool() is running a parallel_for(). No thread may write the world then, except as
    // running_job_kind() allows.
    bool is_thread_pool_running() const noexcept;
    // Returns what the running jobs may write, which matters only while is_thread_pool_running().
    // It is job_kind::make_critters_think until set_running_job_kind() changes it.
    job_kind running_job_kind() const noexcept;
    // Must be called while the pool isn't running.
    void set_running_job_kind(job_kind kind) noexcept;

    // The registry whose pools the world's read-only queries look grids up in, or null.
    // It must outlive the world or be replaced by null first.
    void set_grid_registry(Grid::GridRegistry* reg) noexcept;
    Grid::GridRegistry* grid_registry() noexcept;
    const Grid::GridRegistry* grid_registry() const noexcept;
    // The grid orders given since the last run_grid_orders(). While update_world()'s critters think, it holds
    // only those given with think_context(0).
    Array<grid_order>& grid_orders();
    // Returns the order buffer, grid orders and astar for critter::think() on the thread with this worker_index,
    // 0 without a pool. The astar is null without a pool or a grid registry. set_grid_registry() replaces it.
    struct think_context think_context(u32 worker_index);
    // Returns the order buffers of every think_context(), by worker_index.
    ArrayView<const order_buffer> order_buffers() const;
    // Returns the list in which update_world() puts the frame's critters before they think. Empty between frames.
    Array<thinking_critter>& thinking_critters();
    // Calls chunk::ensure_passability() on every chunk, on thread_pool() when two or more need rebuilding.
    // Call it only on the thread that made the pool, and never while the pool runs.
    void ensure_passability();

    template<typename T, bool sorted = true, typename... Xs>
    requires requires(chunk& c, Xs&&... xs) {
        T{object_id(), c, forward<Xs>(xs)...};
        std::is_base_of_v<object, T>;
    }
    bptr<T> make_object(object_id id, global_coords pos, Xs&&... xs)
    {
        auto ret = bptr<T>(new T{id, operator[](pos.chunk3()), forward<Xs>(xs)...});
        do_make_object(ret, pos, sorted);
        return ret;
    }

    template<bool sorted = true> bptr<scenery> make_scenery(object_id id, global_coords pos, scenery_proto&& proto);

    template<typename T = object> bptr<T> find_object(object_id id);
    template<typename T> requires is_strict_base_of<scenery, T> bptr<T> find_object(object_id id);
    template<typename T = object> const T* find_object(object_id id) const;
    template<typename T> requires is_strict_base_of<scenery, T> const T* find_object(object_id id) const;

    bptr<critter> ensure_player_character(object_id& id, critter_proto p);
    bptr<critter> ensure_player_character(object_id& id);
    static critter_proto make_player_proto();

    struct script_status { bool initialized, finalized; };
    void init_scripts();
    void finish_scripts();
    struct script_status script_status() const;

    bool is_teardown() const;
    object_id object_counter() const;
    [[nodiscard]] object_id make_id();
    void set_object_counter(object_id value);

    std::array<chunk*, 8> neighbors(chunk_coords_ coord);
    std::array<const chunk*, 8> neighbors(chunk_coords_ coord) const;
    bool has_chunks_at_z(i8 z) const noexcept;

    void chunk_table_prepare_frame();
    void check_objects_in_sync() const;
    void set_check_objects_each_frame(bool value);

    static constexpr std::array<Vector2b, 8> neighbor_offsets = {{
        {-1, -1}, {-1,  0}, { 0, -1}, { 1,  1}, { 1,  0}, { 0,  1}, { 1, -1}, {-1,  1},
    }};

    world& operator=(world&& w) noexcept;
    world(world&& w) noexcept;
};

} // namespace floormat
