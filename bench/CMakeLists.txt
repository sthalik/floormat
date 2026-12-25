set(self floormat-benchmark)

file(GLOB sources CONFIGURE_DEPENDS "*.cpp")
# run-pgo.sh trains on this exe, and the R-tree benchmarks would make most of the profile's counts.
list(REMOVE_ITEM sources "${CMAKE_CURRENT_SOURCE_DIR}/rtree.cpp")

find_package(Threads QUIET REQUIRED)
add_library(${self}_o OBJECT "${sources}")
target_sources(${self}_o PRIVATE "../editor/mazes.cpp" "../editor/torture-test.cpp")
if(NOT MSVC)
    # The same timed code took up to 1.49 times as long at another offset mod 64.
    target_compile_options(${self}_o PRIVATE -falign-functions=64)
endif()
add_executable(${self} dummy.cc)
if(NOT MSVC AND CMAKE_CXX_COMPILER_LINKER_ID STREQUAL "LLD")
    # Aligns the library functions LTO compiles into this exe too.
    target_link_options(${self} PRIVATE "LINKER:-mllvm,-align-all-functions=6")
endif()

set(libs
    ${floormat_headless-library}
    Magnum::Magnum
    Magnum::Trade
    nlohmann_json::nlohmann_json
    floormat-common
    floormat-hwy
    Threads::Threads
)
if(TARGET benchmark::benchmark)
    list(APPEND libs benchmark::benchmark)
else()
    list(APPEND libs benchmark)
endif()
target_link_libraries(${self}_o PUBLIC ${libs})

target_link_libraries(${self} PUBLIC ${self}_o floormat-serialize floormat-draw floormat floormat-hash floormat-random)
fm_win32_app_manifest(${self})
fm_install_executable(${self})

function(fm_add_benchmark name)
    add_executable(${name} main.cpp ${ARGN})
    if(NOT MSVC)
        target_compile_options(${name} PRIVATE -falign-functions=64)
    endif()
    if(NOT MSVC AND CMAKE_CXX_COMPILER_LINKER_ID STREQUAL "LLD")
        target_link_options(${name} PRIVATE "LINKER:-mllvm,-align-all-functions=6")
    endif()
    target_link_libraries(${name} PRIVATE
        ${libs} floormat-serialize floormat-draw floormat floormat-hash floormat-random)
    fm_win32_app_manifest(${name})
    fm_install_executable(${name})
endfunction()

fm_add_benchmark(${self}-rtree rtree.cpp cover-world.cpp raycast-dense-world.cpp
                 ../editor/mazes.cpp ../editor/torture-test.cpp)

# Its n:16777216 cases need 1 GiB of 64-byte buffers, more than a 32-bit arena holds.
if(CMAKE_SIZEOF_VOID_P GREATER 4)
    fm_add_benchmark(${self}-slab-large-heap slab-allocator.cpp)
    target_compile_definitions(${self}-slab-large-heap PRIVATE FM_SLAB_BENCH_LARGE_HEAP)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(${self}-alloc-trace-shim SHARED EXCLUDE_FROM_ALL alloc-trace-shim/alloc-trace-shim.cpp)
    # Hidden visibility, the project default, would stop malloc and operator new from interposing.
    # The project's compile options force-include prelude.hpp, which includes Corrade.
    set_target_properties(${self}-alloc-trace-shim PROPERTIES
        CXX_VISIBILITY_PRESET default
        VISIBILITY_INLINES_HIDDEN OFF
        COMPILE_OPTIONS ""
        LINK_OPTIONS "")
    target_link_libraries(${self}-alloc-trace-shim PRIVATE Threads::Threads)
endif()

fm_install_data_files("${CMAKE_CURRENT_SOURCE_DIR}/save" bench/save "*.dat")
