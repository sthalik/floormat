set(CMAKE_DISABLE_IN_SOURCE_BUILD ON)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

cmake_minimum_required(VERSION 3.31 FATAL_ERROR)

# Claim the prefix before project(), not after. project() writes the platform default into
# the cache even when the configure then fails, and it does so without FORCE -- so a single
# failed first configure leaves C:/Program Files in the cache and permanently clears
# CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT, killing any guard placed below.
if(NOT DEFINED CMAKE_INSTALL_PREFIX)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH "")
endif()

# Before project(), which is where CMAKE_SYSTEM_PREFIX_PATH is built. Otherwise find_package()
# searches our own install prefix, and a fresh cache finds the packages this build installed
# rather than the ones in external/.
set(CMAKE_FIND_NO_INSTALL_PREFIX TRUE)

project(floormat C CXX)

set(floormat-amd64 0)
set(floormat-x86 0)
set(floormat-arm64 0)
# CMake documents MinGW and UNIX values only from 4.1, so 3.31 can leave it empty.
set(fm-arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
if(fm-arch STREQUAL "")
    set(fm-arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
if(fm-arch MATCHES "^(x86_64|x64|AMD64|amd64|X86|x86|i[3-6]86)$")
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(floormat-amd64 1)
    else()
        set(floormat-x86 1)
    endif()
elseif(fm-arch MATCHES "^(aarch64|ARM64|arm64)$" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(floormat-arm64 1)
endif()
unset(fm-arch)

set(CMAKE_POLICY_DEFAULT_CMP0069 NEW)
set(CMAKE_POLICY_DEFAULT_CMP0068 NEW)
#set(CMAKE_POLICY_DEFAULT_CMP0117 NEW)
set(CMAKE_POLICY_DEFAULT_CMP0218 OLD)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR "cl.exe lacks C++26 features floormat uses, such as placeholder variables. Use clang-cl.")
endif()
set(CMAKE_CXX_STANDARD 26)
if(MSVC)
    # CMake passes clang-cl -std:c++latest, which is the draft after C++26.
    set(CMAKE_CXX26_STANDARD_COMPILE_OPTION "-clang:-std=c++26")
    set(CMAKE_CXX26_EXTENSION_COMPILE_OPTION "-clang:-std=c++26")
    set(CMAKE_C_STANDARD 17)
else()
    set(CMAKE_C_STANDARD 23)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)
set(CMAKE_CXX_EXTENSIONS FALSE)
set(CMAKE_CXX_SCAN_FOR_MODULES FALSE)

set(CMAKE_C_STANDARD_DEFAULT 11)
set(CMAKE_C_STANDARD_REQUIRED TRUE)
set(CMAKE_C_EXTENSIONS FALSE)

set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_C_LINKER_PREFERENCE_PROPAGATES OFF)
set(CMAKE_CXX_LINKER_PREFERENCE_PROPAGATES ON)
set(CMAKE_POSITION_INDEPENDENT_CODE TRUE)

set(CMAKE_INSTALL_MESSAGE LAZY)
set(CMAKE_COLOR_DIAGNOSTICS ON)

set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH TRUE)
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
set(CMAKE_SKIP_INSTALL_RPATH FALSE)
set(CMAKE_SKIP_RPATH FALSE)

get_property(GENERATOR_IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT GENERATOR_IS_MULTI_CONFIG)
    if("${CMAKE_BUILD_TYPE}" STREQUAL "")
        set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
    endif()
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug;Release;MinSizeRel;RelWithDebInfo")
endif()

if(NOT MSVC)
    set(FLOORMAT_SPLIT-DEBUG-INFO ON CACHE BOOL
        "whether to strip out debug info from foo.exe to foo.exe.debug")
endif()

if(CMAKE_INSTALL_PREFIX STREQUAL "" OR CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH "" FORCE)
endif()

if(NOT DEFINED CMAKE_RUNTIME_OUTPUT_DIRECTORY AND NOT DEFINED CMAKE_LIBRARY_OUTPUT_DIRECTORY AND NOT DEFINED CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/lib")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/lib")
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/bin")

function(sets type)
    list(LENGTH ARGN len)
    math(EXPR rem "${len} % 2")
    if(rem)
        message(FATAL_ERROR "argument count not even")
    endif()
    while(NOT ARGN STREQUAL "")
        list(POP_FRONT ARGN name value)
        set(${name} "${value}" CACHE "${type}" "" FORCE)
    endwhile()
endfunction()

macro(fm_run_hook str)
    if(COMMAND "${str}")
        cmake_language(CALL "${str}")
    endif()
endmacro()

macro(fm_load_userconfig)
    if(NOT DEFINED FLOORMAT_USERCONFIG)
        sets(FILEPATH FLOORMAT_USERCONFIG "${CMAKE_CURRENT_SOURCE_DIR}/userconfig.cmake")
        if(NOT EXISTS "${FLOORMAT_USERCONFIG}")
            if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
                set(ENV{USER} "$ENV{USERNAME}")
            endif()
            if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
                sets(FILEPATH FLOORMAT_USERCONFIG "${CMAKE_CURRENT_SOURCE_DIR}/userconfig-$ENV{USER}@${CMAKE_SYSTEM_NAME}-Clang-MSVC.cmake")
            else()
                sets(FILEPATH FLOORMAT_USERCONFIG "${CMAKE_CURRENT_SOURCE_DIR}/userconfig-$ENV{USER}@${CMAKE_SYSTEM_NAME}-${CMAKE_CXX_COMPILER_ID}.cmake")
            endif()
        endif()
    endif()
    if(NOT FLOORMAT_USERCONFIG STREQUAL "")
        if(EXISTS "${FLOORMAT_USERCONFIG}")
            message(STATUS "Loading user config '${FLOORMAT_USERCONFIG}'")
            include("${FLOORMAT_USERCONFIG}" NO_POLICY_SCOPE)
        else()
            message(STATUS "Can't find user config '${FLOORMAT_USERCONFIG}'")
        endif()
    endif()
endmacro()

if(WIN32)
    if(MSVC)
        set(CMAKE_RC_FLAGS "/nologo /DWIN32")
    endif()
    enable_language(RC)
endif()

# Every main thread gets MSVC's default 1 MiB stack, so a frame too large for Windows also fails elsewhere.
# On Linux and FreeBSD, cmake/stack-size.c sets RLIMIT_STACK, since no linker option can lower it there.
set(FLOORMAT_STACK_SIZE 1048576)
if(MSVC)
    add_link_options(-STACK:${FLOORMAT_STACK_SIZE})
else()
    if(WIN32)
        add_link_options($<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:LINKER:--stack,${FLOORMAT_STACK_SIZE}>)
    elseif(APPLE)
        math(EXPR fm_stack_size_hex "${FLOORMAT_STACK_SIZE}" OUTPUT_FORMAT HEXADECIMAL)
        add_link_options($<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:LINKER:-stack_size,${fm_stack_size_hex}>)
    endif()
endif()

option(BUILD_SHARED_LIBS "Build shared libraries" OFF)

if(NOT "$ENV{FLOORMAT_NO_USERCONFIG}" AND NOT FLOORMAT_NO_USERCONFIG)
    fm_load_userconfig()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    add_library(floormat-stack-size OBJECT cmake/stack-size.c)
    target_compile_definitions(floormat-stack-size PRIVATE FLOORMAT_STACK_SIZE=${FLOORMAT_STACK_SIZE})
endif()

if(WIN32)
    add_definitions(-D_CRT_SECURE_NO_WARNINGS -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_HAS_EXCEPTIONS=0)
    #add_definitions(-D_USE_MATH_DEFINES=1)
    add_compile_definitions(_WIN32_WINNT=0x0A00)
endif()

if(NOT APPLE AND NOT WIN32)
    add_compile_options(-fno-plt)
    add_link_options(-Wl,-z,relro,-z,now)
    add_link_options(-Wl,-z,noexecstack)
endif()

if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-EHsc>)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang\$")
        add_compile_options(-permissive-)
        add_compile_options( -Zc:inline -Zc:__cplusplus)
        add_compile_options(-external:W0)
        add_compile_options(-external:anglebrackets)
        add_compile_options(-Zc:preprocessor -Zc:lambda -Zc:throwingNew)
        add_definitions(-utf-8)
    endif()
    add_compile_options(
        #-wd4244 # warning C4244: 'argument': conversion from 'int' to 'float', possible loss of data
        #-wd4251 # warning C4251: 't::f': class 'x' needs to have dll-interface to be used by clients of class 'y'
        -wd4456  # warning C4456: declaration of 'x' hides previous local declaration
        -wd4458  # warning C4458: declaration of 'keys' hides class member
        -wd4459  # warning C4459: declaration of 'size' hides global declaration
        -wd4127  # warning C4127: conditional expression is constant
        -wd4554  # warning C4554: '<<': check operator precedence for possible error; use parentheses to clarify precedence
        -wd4146  # warning C4146: unary minus operator applied to unsigned type, result still unsigned
        -wd4197  # warning C4197: 'volatile int': top-level volatile in cast is ignored
        -wd4324  # warning C4324: 'x': structure was padded due to alignment specifier
    )
    add_link_options(-DYNAMICBASE -NXCOMPAT)
    add_link_options("$<$<NOT:$<CONFIG:Debug>>:-PDBALTPATH:%_PDB%>")
    if(CMAKE_SIZEOF_VOID_P GREATER 4)
        add_link_options(-HIGHENTROPYVA)
    else()
        add_link_options(-LARGEADDRESSAWARE)
    endif()
else()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang$")
        add_definitions(-D_LIBCPP_REMOVE_TRANSITIVE_INCLUDES)
        #add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:$<$<CONFIG:Debug>:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE>>)
        if(WIN32)
            # Clang 23 on MinGW disables sized deallocation since a libc++ DLL skips a replaced operator delete.
            # https://github.com/llvm/llvm-project/issues/96899
            add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fsized-deallocation>)
        endif()
    else()
        #add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:$<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>>)
        #add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:$<$<CONFIG:Debug>:_GLIBCXX_DEBUG>>)
        #add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:$<$<CONFIG:Debug>:_GLIBCXX_DEBUG_PEDANTIC>>)
    endif()

    if(NOT APPLE)
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fuse-cxa-atexit>)
    endif()
    if(floormat-x86)
        # set_fp_mask() flushes subnormals through MXCSR, which x87 math ignores.
        add_compile_options(-msse2 -mfpmath=sse)
    endif()
    if(WIN32)
        add_link_options(-Wl,--nxcompat -Wl,--dynamicbase)
        if(CMAKE_SIZEOF_VOID_P GREATER 4)
            add_link_options(-Wl,--high-entropy-va)
        else()
            add_link_options(-Wl,--large-address-aware)
        endif()
    endif()
endif()

set_directory_properties(PROPERTIES CORRADE_USE_PEDANTIC_FLAGS OFF)
set_directory_properties(PROPERTIES CORRADE_CXX_STANDARD ${CMAKE_CXX_STANDARD})
set_directory_properties(PROPERTIES INTERFACE_CORRADE_CXX_STANDARD ${CMAKE_CXX_STANDARD})

add_definitions(
    -DIMGUI_DISABLE_OBSOLETE_FUNCTIONS
    -DIMGUI_DISABLE_DEFAULT_FONT
    -DIMGUI_DEFINE_MATH_OPERATORS
)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/no-fast-math.cmake")

# GCC uses the last entry that matches, so the longer prefixes come last.
set(fm_path_options
    "-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/="
    "-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/./="
    "-fmacro-prefix-map=${CMAKE_BINARY_DIR}/=build/")
if(WIN32 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang$")
    # -fmacro-prefix-map implies -ffile-reproducible, which writes __FILE__ with backslashes.
    list(APPEND fm_path_options -fno-file-reproducible)
endif()
add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:${fm_path_options}>")
unset(fm_path_options)

add_subdirectory(external)

if(CMAKE_SIZEOF_VOID_P GREATER_EQUAL 8)
    add_definitions(-DFLOORMAT_64)
endif()

if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/FIcompat/prelude.hpp>)
else()
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-includecompat/prelude.hpp>)
endif()

if(MSVC)
    add_compile_options(-GR-)
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-rtti")
endif()

if(APPLE)
    set(floormat_headless-library Magnum::WindowlessCglApplication)
elseif(WIN32)
    set(floormat_headless-library Magnum::WindowlessWglApplication ntdll)
elseif(MAGNUM_TARGET_EGL)
    set(floormat_headless-library Magnum::WindowlessEglApplication)
else()
    set(floormat_headless-library Magnum::WindowlessGlxApplication)
endif()

include_directories(.)
include_directories(include)

#get_property(_fm-sdl2-include-dirs TARGET SDL2::SDL2 PROPERTY INTERFACE_INCLUDE_DIRECTORIES)
get_property(_fm-json-include-dirs TARGET nlohmann_json::nlohmann_json PROPERTY INTERFACE_INCLUDE_DIRECTORIES)
include_directories(SYSTEM
    "${CORRADE_INCLUDE_DIR}"
    "${MAGNUM_INCLUDE_DIR}"
    "${MAGNUMPLUGINS_INCLUDE_DIR}"
    "${MAGNUMINTEGRATION_INCLUDE_DIR}"
    #"${_fm-sdl2-include-dirs}"
    "${_fm-json-include-dirs}"
)

add_compile_definitions("$<$<NOT:$<CONFIG:Debug>>:FM_NO_DEBUG3>")
add_compile_definitions(JSON_HAS_FILESYSTEM=0 JSON_HAS_EXPERIMENTAL_FILESYSTEM=0 JSON_HAS_RANGES=0)

fm_run_hook(fm-userconfig-src)

if(NOT MSVC)
    add_compile_options(-Wno-float-equal)
    add_compile_options(-Wreturn-type -Werror=return-type)
    add_compile_options(-Wstrict-aliasing -Werror=strict-aliasing)
endif()

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang$")
    add_compile_options(-Wno-shift-op-parentheses)
    add_compile_options(-Wno-logical-op-parentheses)
    add_compile_options(-Wno-c99-compat)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-ambiguous-reversed-operator>)
    # Clang puts its pre-C++20 compatibility warning for parenthesized aggregate init in -Wc++20-extensions.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-c++20-extensions>)
    add_compile_options(-Wno-reserved-macro-identifier)
elseif(NOT MSVC)
    add_compile_options(-Wno-subobject-linkage -Wno-parentheses -Wno-overloaded-virtual)
    # GCC asks for `inline` on always_inline functions. In a .cpp, that leaves callers in other TUs
    # with an undefined symbol.
    add_compile_options(-Wno-attributes)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/win32-app-manifest.cmake")

# install() never deletes a file that is gone from the source directory.
function(fm_install_data_files source destination pattern)
    install(DIRECTORY "${source}/" DESTINATION "share/floormat/${destination}"
            FILES_MATCHING PATTERN "${pattern}" ${ARGN})
    string(CONFIGURE [[
        set(source "@source@")
        set(destination "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/share/floormat/@destination@")
        file(GLOB files RELATIVE "${destination}" "${destination}/@pattern@")
        foreach(file IN LISTS files)
            if(NOT EXISTS "${source}/${file}")
                message(STATUS "Removing: ${destination}/${file}")
                file(REMOVE "${destination}/${file}")
            endif()
        endforeach()
    ]] code @ONLY)
    install(CODE "${code}")
endfunction()

function(fm_install_executable self)
    if(TARGET floormat-stack-size)
        target_sources(${self} PRIVATE $<TARGET_OBJECTS:floormat-stack-size>)
    endif()

    get_property(self_ TARGET "${self}" PROPERTY OUTPUT_NAME)
    if (NOT "${self_}" STREQUAL "")
        set(exe "${self_}")
    else()
        set(exe "${self}")
    endif()
    set(exe "${exe}${CMAKE_EXECUTABLE_SUFFIX}")

    if(NOT MSVC AND NOT APPLE AND FLOORMAT_SPLIT-DEBUG-INFO)
        if(CMAKE_RUNTIME_OUTPUT_DIRECTORY STREQUAL "")
            message(FATAL_ERROR "")
        endif()
        if(NOT CMAKE_OBJCOPY)
            message(FATAL_ERROR "objcopy missing")
        endif()
        if(NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang\$")
            add_custom_command(TARGET ${self} POST_BUILD
                               COMMAND "${CMAKE_OBJCOPY}" --only-keep-debug "${exe}" "${exe}.debug.uncompressed"
                               WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
            add_custom_command(TARGET ${self} POST_BUILD
                               COMMAND "${CMAKE_OBJCOPY}" --compress-debug-sections "${exe}.debug.uncompressed" "${exe}.debug"
                               WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        else()
            add_custom_command(TARGET ${self} POST_BUILD
                               COMMAND "${CMAKE_OBJCOPY}" --only-keep-debug "${exe}" "${exe}.debug"
                               WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
        endif()
        add_custom_command(TARGET ${self} POST_BUILD
                           COMMAND "${CMAKE_OBJCOPY}" --strip-all "${exe}" "${exe}.nodebug"
                           COMMAND "${CMAKE_OBJCOPY}" --add-gnu-debuglink=${exe}.debug "${exe}.nodebug"
                           # BYPRODUCTS "${exe}.debug" "${exe}.nodebug"
                           WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
        )
        install(FILES "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${exe}.debug" DESTINATION bin)
        install(PROGRAMS "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${exe}.nodebug" RENAME "${exe}" DESTINATION bin)
    else()
        install(PROGRAMS "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${exe}" DESTINATION bin)
        if(MSVC)
            install(FILES $<TARGET_PDB_FILE:${self}> DESTINATION bin OPTIONAL)
        endif()
    endif()
endfunction()

corrade_add_resource(floormat_shader_res_src "shaders/resources.conf")
if(NOT MSVC)
    set_property(SOURCE "${floormat_shader_res_src}" APPEND PROPERTY COMPILE_OPTIONS "-w") # no warnings
endif()
add_library(floormat-shader-res OBJECT ${floormat_shader_res_src})
target_link_libraries(floormat-shader-res PRIVATE Corrade::Utility Magnum)


add_subdirectory(src)
add_subdirectory(main)
add_subdirectory(hash)
add_subdirectory(random)
if(WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(i386|x86_64|X86|x64)$") # TODO: Linux
    add_subdirectory(steam)
endif()
add_subdirectory(draw)
add_subdirectory(serialize)
add_subdirectory(editor)
add_subdirectory(test)
add_subdirectory(jxl-encoder)
add_subdirectory(jxl-convert)
add_subdirectory(anim-crop-tool)
add_subdirectory(wall-tileset-tool)

find_package(benchmark QUIET)
if(TARGET benchmark::benchmark OR TARGET benchmark)
    add_subdirectory(bench)
endif()

function(fm_install_assets)
    set(CMAKE_INSTALL_MESSAGE NEVER)
    foreach(subdir images anim scenery vobj ground walls)
        file(GLOB art-files "${CMAKE_CURRENT_SOURCE_DIR}/assets/art/${subdir}/*")
        if(NOT art-files)
            message(FATAL_ERROR "assets/art/${subdir} is empty, run 'git submodule update --init'")
        endif()
        install(DIRECTORY "assets/art/${subdir}" DESTINATION "share/floormat/art" PATTERN ".git" EXCLUDE)
    endforeach()
endfunction()
fm_install_assets()

fm_install_data_files("${CMAKE_CURRENT_SOURCE_DIR}/doc/saves" save "*.dat" PATTERN "quicksave.dat" EXCLUDE)

fm_run_hook(fm-userconfig-post)

if(MSVC)
    # CMake passes clang-cl paths with backslashes, and a prefix map replaces only the part it matches.
    # With an entry for its whole directory, __FILE__ has forward slashes only.
    function(fm_map_directories dir)
        get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
        foreach(subdir IN LISTS subdirs)
            fm_map_directories("${subdir}")
        endforeach()

        string(REGEX REPLACE "([][+.*?()^$|\\])" "\\\\\\1" regex "${CMAKE_SOURCE_DIR}")
        set(regex "^${regex}/(.*[^./])$")
        set(includes "$<LIST:FILTER,$<TARGET_PROPERTY:INCLUDE_DIRECTORIES>,INCLUDE,${regex}>")
        get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_property(type TARGET "${target}" PROPERTY TYPE)
            if(type MATCHES "^(INTERFACE_LIBRARY|UTILITY)$")
                continue()
            endif()
            get_property(sources TARGET "${target}" PROPERTY SOURCES)
            string(GENEX_STRIP "${sources}" sources)
            set(dirs "")
            foreach(source IN LISTS sources)
                cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${dir}" NORMALIZE)
                cmake_path(GET source PARENT_PATH source)
                list(APPEND dirs "${source}")
            endforeach()
            list(REMOVE_DUPLICATES dirs)
            list(FILTER dirs INCLUDE REGEX "${regex}")
            list(TRANSFORM dirs REPLACE "${regex}" "-fmacro-prefix-map=\\0/=\\1/")
            list(APPEND dirs "$<LIST:TRANSFORM,${includes},REPLACE,${regex},-fmacro-prefix-map=\\0/=\\1/>")
            target_compile_options("${target}" PRIVATE
                "$<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:${dirs}>")
        endforeach()
    endfunction()
    fm_map_directories("${CMAKE_SOURCE_DIR}")
endif()

add_test(floormat-testsuite "${CMAKE_INSTALL_PREFIX}/bin/floormat-test")

enable_testing()
if(NOT TARGET "corrade-test")
    add_custom_target(corrade-test COMMENT "CORRADE_TEST is disabled")
endif()
