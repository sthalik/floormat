#pragma once
#undef FM_NO_DEBUG
#include "compat/assert.hpp"
#include "compat/defs.hpp"

namespace floormat {

struct chunk_coords;
struct chunk_coords_;
class chunk;
class world;

} // namespace floormat

namespace floormat::Test {

chunk& make_test_chunk(world& w, chunk_coords_ ch);
Array<char> write_old_savegame(world& w, ArrayView<const StringView> scenery_names);
bool has_gl_context();
ScopeGuard silence_gl_debug_output();

void test_alloc_trace_replay();
void test_anim_def();
void test_astar();
void test_astar_pool();
void test_atomic();
void test_atomic_wait();
void test_bitmask();
void test_bitset();
void test_bptr();
void test_bptr_intrusive();
void test_chacha();
void test_chase_lev_deque();
void test_checked_cast();
void test_chunk_iter();
void test_clickable();
void test_combinations();
void test_coords();
void test_intra_coord();
void test_corridor();
void test_cover_point();
void test_cover_point2();
void test_cover_point3();
void test_cover_point4();
void test_cover_point5();
void test_cover_point6();
void test_cpu_topology();
void test_crc64();
void test_critter();
void test_critter_walk();
void test_debug();
void test_dijkstra();
void test_dijkstra_reference();
void test_emit_quick();
void test_enumerate();
void test_entity();
void test_erase_if();
void test_event_count();
void test_thread_pool();
void test_filter();
void test_format();
void test_fps();
void test_function_view();
void test_getopt();
void test_gl_call();
void test_gl_error();
void test_grid();
void test_guard_page_deallocating_twice_after_address_reuse();
void test_guard_page_deallocating_with_wrong_size();
void test_guard_page_memory_resource();
void test_guard_page_memory_resource_threads();
void test_guard_page_writing_past_buffer_end();
void test_hash();
void test_heap_array();
void test_hole();
void test_inplace_array();
void test_inplace_function();
void test_json();
void test_json2();
void test_json3();
void test_latch();
void test_lisp_heap_tree();
void test_lisp_keyword_with_underscore();
void test_lisp_name_with_control_character();
void test_lisp_reader();
void test_lisp_writer();
void test_loader();
void test_loader2();
void test_loader3();
void test_local();
void test_magnum_math();
void test_map();
void test_math();
void test_multi_level_table();
void test_object_type_dispatch();
void test_pairwise();
void test_passability_bbox();
void test_path();
void test_pool_registry();
void test_random();
void test_range_algorithms();
void test_raycast();
void test_raycast_line();
void test_reverse_iterator();
void test_rtree();
void test_rtree_pool();
void test_rtree_upstream();
void test_saturate_cast();
void test_save();
void test_saves();
void test_scenery();
void test_scratch_buffer();
void test_search_result_threads();
void test_sequence_traits();
void test_shader();
void test_simd_rtree();
void test_slab_16_byte_buffer_freed_again_after_cache_flush();
void test_slab_4096_byte_buffer_freed_again_after_cache_flush();
void test_slab_64_byte_array_freed_as_128_bytes();
void test_slab_allocator();
void test_slab_allocator_threads();
void test_slab_array_extent_freed_twice_multi_threaded();
void test_slab_array_extent_freed_twice_single_threaded();
void test_slab_buffer_freed_into_given_back_slab();
void test_slab_buffer_freed_twice_multi_threaded();
void test_slab_buffer_freed_twice_single_threaded();
void test_slab_cached_array_freed_twice();
void test_slab_wrong_deallocation_with_cached_arrays(u32 i);
void test_slab_large_buffer_freed_inside_arena();
void test_slab_two_threads_allocating_single_threaded();
constexpr inline u32 num_slab_wrong_deallocations = 158 + 2 * fm_ASAN;
[[noreturn]] void test_slab_wrong_deallocation(u32 i);
void test_slide();
void test_sorted_string_map();
void test_spatial_index();
void test_spinlock();
void test_split();
void test_sprite_atlas();
void test_spritebatch();
void test_sprites();
void test_sweep_aabb();
void test_util();
void test_variant();
void test_virtual_memory();
void test_vqsort();
void test_texcoords();
void test_thread_id();
void test_tie();
void test_timer();
void test_wall_atlas();
void test_wall_atlas2();
void test_zip();

} // namespace floormat::Test
