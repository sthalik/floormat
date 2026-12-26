set(self floormat-test)
file(GLOB sources CONFIGURE_DEPENDS "*.cpp")

file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/test")

find_package(Threads QUIET REQUIRED)
add_library(${self}_o OBJECT "${sources}")
target_sources(${self}_o PRIVATE "../main/clickable.cpp" "../bench/alloc-trace-replay.cpp")
target_link_libraries(${self}_o PUBLIC
    ${floormat_headless-library}
    Magnum::GL Magnum::Trade
    nlohmann_json::nlohmann_json
    floormat-common
    floormat-hwy
    Threads::Threads
)
# test_vqsort makes NaN keys and orders them with isnan().
fm_no_fast_math(FINITE_MATH_ONLY MSVC SOURCE vqsort.cpp)
set_source_files_properties(
    multi-level-table.cpp multi-level-table-bits.cpp multi-level-table-plane.cpp multi-level-table-space.cpp
    PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Wno-larger-than>")

add_executable(${self} dummy.cc)
target_link_libraries(${self} ${self}_o floormat-shader-res floormat-serialize floormat floormat-hash floormat-random)

fm_win32_app_manifest(${self})
fm_install_executable(${self})

foreach(target ${self}-atomic ${self}-atomic-delays)
    add_executable(${target} EXCLUDE_FROM_ALL
        atomic/main.cpp atomic.cpp atomic-wait.cpp chase-lev-deque.cpp event-count.cpp thread-pool.cpp executor.cpp
        guard-page-memory-resource.cpp slab-allocator-threads.cpp slab-allocator-common.cpp thread-cpu-time.cpp
        ../compat/atomic.cpp ../compat/atomic-wait.cpp ../compat/atomic-wrapper.cpp ../compat/atomic-flag-wrapper.cpp
        ../compat/valgrind.cpp ../compat/abort-behavior.cpp ../compat/thread-pool.cpp ../compat/arch.cpp
        ../compat/slab-allocator.cpp ../compat/slab-arena.cpp ../compat/guard-page-memory-resource.cpp
        ../compat/virtual-memory.cpp ../compat/spinlock.cpp ../compat/superpage.cpp ../compat/strerror.cpp
        ../compat/format.cpp ../compat/executor.cpp ../random/random.cpp ../random/os-seed.cpp ../random/chacha.cpp
        ../compat/thread-id.cpp ../compat/timer.cpp
    )
    target_include_directories(${target} SYSTEM PRIVATE
        $<TARGET_PROPERTY:Corrade::Utility,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:Magnum::Magnum,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:floormat-common,INTERFACE_INCLUDE_DIRECTORIES>
    )
    target_link_libraries(${target} Threads::Threads Corrade::Utility fmt::fmt floormat-hwy)
    set_target_properties(${target} PROPERTIES BUILD_WITH_INSTALL_RPATH OFF)
    if(WIN32)
        target_link_libraries(${target} synchronization bcrypt)
    endif()
endforeach()
target_compile_definitions(${self}-atomic-delays PRIVATE FM_ATOMIC_RANDOM_DELAYS)

file(GLOB files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/save/*.dat")
foreach(file ${files})
    install(FILES "${file}" DESTINATION "${CMAKE_BINARY_DIR}/test/save")
endforeach()

file(GLOB files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/json/*.json")
foreach(file ${files})
    install(FILES "${file}" DESTINATION "${CMAKE_BINARY_DIR}/test/json")
endforeach()
