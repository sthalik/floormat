#include "app.hpp"
#include "xfail-test.hpp"
#include "loader/loader.hpp"
#include "src/log.hpp"
#include "compat/any-of.hpp"
#include "compat/array-size.hpp"
#include "compat/broken-gl-extensions.hpp"
#include "compat/container-traits.inl"
#include "compat/debug.hpp"
#include "compat/erase-if.hpp"
#include "compat/format.inl"
#include "compat/headless.hpp"
#include "compat/sysexits.hpp"
#include "compat/nanosecond.hpp"
#include "compat/timer.hpp"
#include "loader/loader.hpp"
#include <stdlib.h> // NOLINT(*-deprecated-headers)
#include <cstdio>
#include <cr/Arguments.h>
#include <cr/GrowableArray.h>
#include <cr/StaticArray.h>
#include <mg/Functions.h>

namespace floormat::Test {

namespace {

bool gl_context = false;

enum class gl_use : u8 { none, required, };

struct test_entry
{
    StringView name;
    void(*function)();
    gl_use gl;
    bool is_xfail_test;
    // Every i below num_cases gets a child process of its own, which calls run_case(i) in place of function().
    void(*run_case)(u32 i) = nullptr;
    u32 num_cases = 0;
    u32 case_run_in_process = 0;
};

constexpr auto SV_flags = StringViewFlag::Global|StringViewFlag::NullTerminated;

#define FM_TEST_(name, gl, is_xfail_test) \
    { ( StringView{#name, array_size(#name)-1, SV_flags} ), ( &(name) ), (gl), (is_xfail_test), }
#define FM_TEST(name) FM_TEST_(name, gl_use::none, false)
#define FM_TEST_GL(name) FM_TEST_(name, gl_use::required, false)
#define FM_XFAIL_TEST(name) FM_TEST_(name, gl_use::none, true)
#define FM_XFAIL_TEST_CASES(name, num_cases) \
    { ( StringView{#name, array_size(#name)-1, SV_flags} ), nullptr, gl_use::none, true, \
      ( &(name) ), (num_cases), }

constexpr test_entry test_list[] = {
    FM_TEST(test_local),
    // fast
    FM_TEST(test_magnum_math),
    FM_TEST(test_util),
    FM_TEST(test_split),
    FM_TEST(test_getopt),
    FM_TEST(test_enumerate),
    FM_TEST(test_zip),
    FM_TEST(test_tie),
    FM_TEST(test_sequence_traits),
    FM_TEST(test_variant),
    FM_TEST(test_checked_cast),
    FM_TEST(test_saturate_cast),
    FM_TEST(test_heap_array),
    FM_TEST(test_map),
    FM_TEST(test_sorted_string_map),
    FM_TEST(test_combinations),
    FM_TEST(test_range_algorithms),
    FM_TEST(test_erase_if),
    FM_TEST(test_pairwise),
    FM_TEST(test_filter),
    FM_TEST(test_reverse_iterator),
    FM_TEST(test_math),
    FM_TEST(test_virtual_memory),
    FM_TEST(test_guard_page_memory_resource),
    FM_XFAIL_TEST(test_guard_page_deallocating_twice_after_address_reuse),
    FM_XFAIL_TEST(test_guard_page_deallocating_with_wrong_size),
    FM_XFAIL_TEST(test_guard_page_writing_past_buffer_end),
    FM_TEST(test_slab_allocator),
    FM_XFAIL_TEST(test_slab_buffer_freed_twice_single_threaded),
    FM_XFAIL_TEST(test_slab_buffer_freed_twice_multi_threaded),
    FM_XFAIL_TEST(test_slab_cached_array_freed_twice),
    FM_XFAIL_TEST_CASES(test_slab_wrong_deallocation_with_cached_arrays, 8),
    FM_XFAIL_TEST(test_slab_16_byte_buffer_freed_again_after_cache_flush),
    FM_XFAIL_TEST(test_slab_4096_byte_buffer_freed_again_after_cache_flush),
    FM_XFAIL_TEST(test_slab_64_byte_array_freed_as_128_bytes),
    FM_XFAIL_TEST(test_slab_array_extent_freed_twice_single_threaded),
    FM_XFAIL_TEST(test_slab_array_extent_freed_twice_multi_threaded),
    FM_XFAIL_TEST(test_slab_buffer_freed_into_given_back_slab),
    FM_XFAIL_TEST(test_slab_large_buffer_freed_inside_arena),
    FM_TEST(test_alloc_trace_replay),
    FM_TEST(test_rtree_pool),
    FM_TEST(test_rtree_upstream),
    FM_TEST(test_simd_rtree),
    FM_TEST(test_spatial_index),
    FM_TEST(test_astar_pool),
    FM_TEST(test_pool_registry),
    FM_TEST(test_coords),
    FM_TEST(test_clickable),
    FM_TEST(test_intra_coord),
    FM_TEST(test_crc64),
    FM_TEST(test_random),
    FM_TEST(test_chacha),
    FM_TEST(test_bptr),
    FM_TEST(test_bptr_intrusive),
    FM_TEST(test_chunk_iter),
    FM_TEST(test_entity),
    FM_TEST(test_format),
    FM_TEST(test_debug),
    FM_TEST(test_fps),
    FM_TEST(test_timer),
    FM_TEST(test_cpu_topology),
    FM_TEST(test_texcoords),
    FM_TEST_GL(test_shader),
    FM_TEST(test_vqsort),
    // normal

    FM_TEST(test_bitmask),
    FM_TEST(test_soft_assert),
    FM_TEST(test_lisp_reader),
    FM_TEST(test_lisp_heap_tree),
    FM_TEST(test_lisp_writer),
    FM_XFAIL_TEST(test_lisp_keyword_with_underscore),
    FM_XFAIL_TEST(test_lisp_name_with_control_character),
    FM_TEST(test_loader),
    FM_TEST(test_scenery),
    FM_TEST(test_object_type_dispatch),
    FM_TEST_GL(test_emit_quick),
    FM_TEST(test_raycast_line),
    FM_TEST(test_raycast),
    FM_TEST(test_passability_bbox),
    FM_TEST(test_bitset),
    FM_TEST(test_hash),
    FM_TEST(test_anim_def),
    FM_TEST(test_wall_atlas),
    FM_TEST(test_wall_atlas2),
    // the rest are slow
    FM_TEST(test_grid),
    FM_TEST(test_rtree),
    FM_TEST(test_astar),
    FM_TEST(test_hole),
    FM_TEST(test_save),
    FM_TEST(test_spinlock),
    FM_TEST(test_thread_id),
    FM_TEST(test_atomic),
    FM_TEST(test_atomic_wait),
    FM_TEST(test_chase_lev_deque),
    FM_TEST(test_guard_page_memory_resource_threads),
    FM_TEST(test_slab_allocator_threads),
#ifndef FM_NO_DEBUG3
    FM_XFAIL_TEST(test_slab_two_threads_allocating_single_threaded),
    FM_XFAIL_TEST_CASES(test_slab_wrong_deallocation, num_slab_wrong_deallocations),
#endif
    FM_TEST(test_event_count),
    FM_TEST(test_latch),
    FM_TEST(test_thread_pool),
    FM_TEST(test_search_result_threads),
    FM_TEST(test_inplace_function),
    FM_TEST(test_inplace_array),
    FM_TEST(test_scratch_buffer),
    FM_TEST(test_path),
    FM_TEST(test_function_view),
    FM_TEST_GL(test_gl_error),
    FM_TEST_GL(test_gl_call),
    FM_TEST_GL(test_sprite_atlas),
    FM_TEST(test_spritebatch),
    FM_TEST(test_critter),
    FM_TEST(test_sweep_aabb),
    FM_TEST(test_critter_walk),
    FM_TEST(test_slide),
    FM_TEST(test_corridor),
    FM_TEST(test_dijkstra),
    FM_TEST(test_dijkstra_reference),
    FM_TEST(test_cover_point),
    FM_TEST(test_cover_point2),
    FM_TEST(test_cover_point3),
    FM_TEST(test_cover_point4),
    FM_TEST(test_cover_point5),
    FM_TEST(test_cover_point6),
    FM_TEST(test_loader2),
    FM_TEST(test_loader3),
    FM_TEST(test_saves),
    FM_TEST_GL(test_sprites),
    FM_TEST(test_multi_level_table),
    // Comes last because ScratchBuffer never frees the 1.7 GiB that read_text() takes from it.
    FM_TEST(test_lisp_long_text),
};

#undef FM_XFAIL_TEST
#undef FM_TEST_GL
#undef FM_TEST
#undef FM_TEST_

struct options
{
    u32 repeat;
    bool no_gl;
    bool is_xfail_test_run_in_process;
    Array<test_entry> tests;
};

} // namespace

bool has_gl_context() { return gl_context; }

namespace {

FM_APPLICATION::Configuration make_gl_conf()
{
    disable_zink_descriptor_buffers();
    FM_APPLICATION::Configuration conf;
    Platform::WindowlessGLContext context{conf};
    if (context.isCreated() && context.makeCurrent())
    {
        conf.addDisabledExtensions(get_broken_gl_extensions());
        context.release();
    }
    return conf;
}

} // namespace

struct App final : private FM_APPLICATION
{
    using Application = FM_APPLICATION;
    explicit App(const Arguments& arguments, options&& opts);
    ~App();

    int exec() override;

private:
    Array<test_entry> tests;
    u32 repeat;
    bool is_xfail_test_run_in_process;
};

App::App(const Arguments& arguments, options&& opts):
      Application{arguments, NoCreate},
      tests{move(opts.tests)},
      repeat{opts.repeat},
      is_xfail_test_run_in_process{opts.is_xfail_test_run_in_process}
{
    if (!opts.no_gl)
    {
#if !defined __APPLE__ && !defined _WIN32 && !defined MAGNUM_TARGET_EGL
        // Xvfb resets when its last client disconnects, and XOpenDisplay fails during the reset.
        Display* const display = XOpenDisplay(nullptr);
#endif
        createContext(make_gl_conf());
#if !defined __APPLE__ && !defined _WIN32 && !defined MAGNUM_TARGET_EGL
        if (display)
            XCloseDisplay(display);
#endif
        gl_context = true;
    }
}

App::~App()
{
    loader.destroy();
}

namespace {

void run_xfail_test_cases(const test_entry& e)
{
    struct running_case
    {
        xfail_test_process process;
        char name[128];
    };
    // One thread starts every process, because fork() under ASan on FreeBSD can deadlock with a starting thread.
    running_case running_cases[8];
    u32 num_started = 0;
    for (u32 num_finished = 0; num_finished < e.num_cases; num_finished++)
    {
        for (; num_started < e.num_cases && num_started - num_finished < array_size(running_cases); num_started++)
        {
            auto& c = running_cases[num_started % array_size(running_cases)];
            snformat(c.name, "{}:{}", e.name.data(), num_started);
            c.process = start_xfail_test(c.name);
        }
        const auto& c = running_cases[num_finished % array_size(running_cases)];
        finish_xfail_test(c.process, c.name);
    }
}

void run_test(const test_entry& e, bool is_xfail_test_run_in_process)
{
    if (!e.is_xfail_test)
        (*e.function)();
    else if (is_xfail_test_run_in_process)
    {
        prepare_process_for_xfail_test();
        if (e.num_cases)
            (*e.run_case)(e.case_run_in_process);
        else
            (*e.function)();
    }
    else if (e.num_cases)
        run_xfail_test_cases(e);
    else
        run_xfail_test(e.name);
}

void run_tests(ArrayView<const test_entry> list, bool quiet, bool is_xfail_test_run_in_process)
{
    if (quiet)
    {
        for (const auto& e : list)
            if (e.gl != gl_use::required || has_gl_context())
                run_test(e, is_xfail_test_run_in_process);
        return;
    }

    FILE* const s = stdout;
    constexpr auto get_time = [](auto&& fn) {
        Time t;
        fn();
        return Time::to_milliseconds(t.update());
    };

    unsigned longest_name = 0;
    for (auto e : list)
        longest_name = Math::max(longest_name, (unsigned)e.name.size());

    std::fflush(s);

    for (const auto& e : list)
    {
        const auto name = e.name.exceptPrefix("test_"_s);
        std::fwrite(name.data(), name.size(), 1, s);

        const auto padding = longest_name + 1 - (unsigned)name.size();
        for (auto i = 0u; i < padding; i++)
            std::fputc(' ', s);
        std::fflush(s);

        const bool skip = e.gl == gl_use::required && !has_gl_context();
        auto ms = skip ? 0.f : get_time([&] { run_test(e, is_xfail_test_run_in_process); });
        if (skip)
            std::fprintf(s, "%12s\n", "-");
        else
            std::fprintf(s, "%9.1f ms\n", (double)ms);
        std::fflush(s);
    }
}

} // namespace

int App::exec()
{
    const bool quiet = is_log_quiet();

    for (auto i = 0u; i < repeat; i++)
    {
        if (repeat > 1)
        {
            std::printf("=== iteration %u/%u\n", i+1, repeat);
            std::fflush(stdout);
        }
        run_tests(tests, quiet, is_xfail_test_run_in_process);
    }

    return 0;
}

namespace {

bool name_matches(StringView name, StringView arg)
{
    name = name.exceptPrefix("test_"_s);
    if (name.size() != arg.size())
        return false;
    for (auto i = 0u; i < (u32)name.size(); i++)
        if (arg[i] != name[i] && !(arg[i] == '-' && name[i] == '_'))
            return false;
    return true;
}

Array<test_entry> select_tests(const Corrade::Utility::Arguments& args)
{
    constexpr auto list_size = (u32)array_size(test_list);
    Array<test_entry> tests;
    arrayReserve(tests, list_size);
    bool seen[list_size] = {};
    const auto count = (u32)args.arrayValueCount("tests");
    bool all = count == 0;

    for (auto i = 0u; i < count; i++)
    {
        const auto arg = args.arrayValue<StringView>("tests", i);
        if (arg == "all"_s)
        {
            all = true;
            continue;
        }
        auto j = 0u;
        while (j < list_size && !name_matches(test_list[j].name, arg))
            j++;
        if (j == list_size)
        {
            ERR << "unknown test" << quoted(arg);
            std::exit(EX_USAGE);
        }
        if (!seen[j])
        {
            seen[j] = true;
            arrayAppend(tests, test_list[j]);
        }
    }

    if (all)
    {
        arrayClear(tests);
        arrayAppend(tests, ArrayView<const test_entry>{test_list});
    }
    return tests;
}

// The name of a test with cases ends in ":" and the case's index.
Array<test_entry> select_xfail_test(const Corrade::Utility::Arguments& args, StringView name_and_case)
{
    if (args.arrayValueCount("tests") != 0)
    {
        ERR << "--run-xfail can't be used with test names";
        std::exit(EX_USAGE);
    }
    const auto parts = name_and_case.partition(':');
    const auto name = parts[0];
    constexpr auto list_size = (u32)array_size(test_list);
    auto i = 0u;
    while (i < list_size && !(test_list[i].is_xfail_test && name_matches(test_list[i].name, name)))
        i++;
    u32 xfail_case = 0;
    const bool has_case = parts[2] && std::sscanf(parts[2].data(), "%u", &xfail_case) == 1;
    if (i == list_size || has_case != (test_list[i].num_cases != 0) ||
        has_case && xfail_case >= test_list[i].num_cases)
    {
        ERR << "unknown xfail test" << quoted(name_and_case);
        std::exit(EX_USAGE);
    }
    Array<test_entry> tests;
    arrayAppend(tests, test_list[i]);
    tests[0].case_run_in_process = xfail_case;
    return tests;
}

options parse_cmdline(int argc, char** argv)
{
    using Corrade::Utility::Arguments;
    Arguments args{};
    args.addSkippedPrefix("magnum")
        .addArrayArgument("tests").setHelp("tests", "tests to run, in this order; none or 'all' runs every test", "NAME")
        .addOption("repeat", "1").setHelp("repeat", "run the tests N times", "N")
        .addBooleanOption("no-gl").setHelp("no-gl", "don't create a GL context, skip the tests that need one")
        .addBooleanOption("gl-only").setHelp("gl-only", "run only the tests that need a GL context")
        .addOption("run-xfail").setHelp("run-xfail", "run only xfail test NAME, in this process", "NAME")
        .addBooleanOption('l', "list-tests").setHelp("list-tests", "print the tests that would run, then exit")
        // addArrayArgument() requires at least one value. Zero names runs every test.
        .setParseErrorCallback([](const Arguments&, Arguments::ParseError error, const std::string& key) {
            return error == Arguments::ParseError::MissingArgument && key == "tests";
        })
        .parse(argc, argv);
    const auto str = args.value<StringView>("repeat");
    u32 value = 0;
    int n = 0;
    // same digit guard as editor/app.cpp parse_uint
    if (str.isEmpty() || str[0] < '0' || str[0] > '9' ||
        std::sscanf(str.data(), "%u%n", &value, &n) != 1 || (usize)n != str.size() || value == 0)
    {
        ERR << "invalid --repeat argument" << quoted(str) << nospace(": should be a positive number");
        std::exit(EX_USAGE);
    }
    const bool no_gl = args.isSet("no-gl");
    if (no_gl && args.isSet("gl-only"))
    {
        ERR << "--gl-only and --no-gl can't be used together";
        std::exit(EX_USAGE);
    }
    const auto xfail_test_name = args.value<StringView>("run-xfail");
    const bool is_xfail_test_run_in_process = !xfail_test_name.isEmpty();
    auto tests = is_xfail_test_run_in_process ? select_xfail_test(args, xfail_test_name) : select_tests(args);
    if (args.isSet("gl-only"))
        erase_if(tests, [](const test_entry& e) { return e.gl != gl_use::required; });
    if (args.isSet("list-tests"))
    {
        for (const auto& e : tests)
            std::printf("%s\n", e.name.exceptPrefix("test_"_s).data());
        std::exit(0);
    }
    const bool uses_gl = any_of(tests, [](const test_entry& e) { return e.gl != gl_use::none; });
    return { value, no_gl || !uses_gl, is_xfail_test_run_in_process, move(tests) };
}

} // namespace

} // namespace floormat::Test

int main(int argc, char** argv)
{
    floormat::loader_::maybe_init_system();
    if (const auto* s = std::getenv("MAGNUM_LOG"); !s || !*s)
    {
#ifdef _WIN32
        ::_putenv("MAGNUM_LOG=default");
#else
        ::setenv("MAGNUM_LOG", "default", 0);
#endif
    }
    auto opts = floormat::Test::parse_cmdline(argc, argv);
    auto app = floormat::Test::App{{argc, argv}, floormat::move(opts)};
    return app.exec();
}
