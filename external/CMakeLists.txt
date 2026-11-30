project(floormat-external)

if(NOT DEFINED FLOORMAT_SUBMODULE-SDL2)
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        set(FLOORMAT_SUBMODULE-SDL2 OFF CACHE BOOL
            "SDL2 as a submodule")
    endif()
endif()

set(FLOORMAT_SUBMODULE-SDL2 ON CACHE BOOL
    "SDL2 as submodule")

if(NOT DEFINED FLOORMAT_SUBMODULE-BENCHMARK)
    find_package(benchmark QUIET)
    if(benchmark_FOUND)
        set(FLOORMAT_SUBMODULE-BENCHMARK OFF CACHE BOOL
            "Benchmark as a submodule")
    endif()
endif()

set(FLOORMAT_SUBMODULE-BENCHMARK ON CACHE BOOL
    "Benchmark as a submodule")

set(FLOORMAT_SUBMODULE-HWY ON CACHE BOOL
    "Highway as a submodule")

set(FLOORMAT_SUBMODULE-JXL ON CACHE BOOL
    "libjxl as a submodule")

set(FLOORMAT_SUBMODULE-DEPENDENCIES ON CACHE BOOL
    "Use dependencies included in the source directory (needs git submodule update --init).")

foreach(_module corrade magnum magnum-integration magnum-plugins)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/${_module}/modules")
endforeach()

if(MSVC)
    add_link_options(-WX:NO)
    set_property(DIRECTORY APPEND PROPERTY STATIC_LIBRARY_OPTIONS
        -IGNORE:4006 #warning LNK4006: main already defined in x.cpp.obj; second definition ignored
    )
    add_compile_options(
        -wd4244 # warning C4244: 'argument': conversion from 'int' to 'float', possible loss of data
        -wd4312 # warning C4312: 'reinterpret_cast': conversion from 'GLenum' to 'void *' of greater size
        -wd4251 # warning C4251: 't::f': class 'x' needs to have dll-interface to be used by clients of class 'y'
        -wd4456 # warning C4456: declaration of 'x' hides previous local declaration
        -wd4457 # warning C4457: declaration of 'name' hides function parameter
        -wd4244 # warning C4244: 'initializing': conversion from 'unsigned int' to '_Ty', possible loss of data
        -wd4005 # warning C4005: '_USE_MATH_DEFINES': macro redefinition
        -wd4910 # warning C4910: '__declspec(dllexport)' and 'extern' are incompatible on an explicit instantiation
        -wd4661 # warning C4661:  no suitable definition provided for explicit template instantiation request
        -wd4267 # warning C4267: 'initializing': conversion from 'size_t' to '_Ty2', possible loss of data
        -wd5311 # warning C5311: A literal-operator-id of the form 'operator string-literal identifier' has been deprecated
    )
else()
    add_compile_options(
        -Wno-error
        -Wno-undef
        -Wno-cast-function-type
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang\$")
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-template>)
    endif()
    if(CMAKE_COMPILER_IS_GNUCXX AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 16)
        add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-sfinae-incomplete>)
    endif()
    #set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-old-style-cast")
endif()

if(FLOORMAT_SUBMODULE-DEPENDENCIES)
    add_definitions(
        -DJSON_HAS_THREE_WAY_COMPARISON=1
    )
    sets(STRING
         SDL_ASSERTIONS                         release
         SDL_INSTALL_CMAKEDIR                   "share/cmake/SDL2"
         NLOHMANN_JSON_CONFIG_INSTALL_DIR       "share/cmake/nlohmann_json"
    )
    sets(BOOL

         FMT_SYSTEM_HEADERS                                 ON
         FMT_MODULE                                         OFF # GCC 14 ICE <https://github.com/sthalik/floormat/actions/runs/23699910581/job/69041568292>

         JSON_Diagnostics                                   ON
         JSON_Install                                       OFF
         JSON_MultipleHeaders                               ON
         JSON_SystemInclude                                 ON

         CORRADE_BUILD_STATIC                               OFF
         CORRADE_PLUGINMANAGER_NO_DYNAMIC_PLUGIN_SUPPORT    OFF
         MAGNUM_BUILD_STATIC                                OFF
         MAGNUM_BUILD_PLUGINS_STATIC                        OFF

         CORRADE_BUILD_STATIC_UNIQUE_GLOBALS                OFF
         CORRADE_BUILD_TESTS                                ON
         CORRADE_BUILD_DEPRECATED                           OFF
         CORRADE_MSVC_COMPATIBILITY                         OFF
         CORRADE_UTILITY_USE_ANSI_COLORS                    ON
         CORRADE_WITH_TESTSUITE                             ON
         CORRADE_WITH_INTERCONNECT                          OFF
         MAGNUM_BUILD_TESTS                                 ON
         MAGNUM_BUILD_GL_TESTS                              ON
         MAGNUM_BUILD_DEPRECATED                            OFF

         MAGNUM_WITH_SDL2APPLICATION                        ON
         MAGNUM_WITH_WINDOWLESSWGLAPPLICATION               OFF
         MAGNUM_WITH_WINDOWLESSGLXAPPLICATION               OFF
         MAGNUM_WITH_WINDOWLESSCGLAPPLICATION               OFF

         MAGNUM_WITH_ANYAUDIOIMPORTER                       OFF
         MAGNUM_WITH_ANYIMAGEIMPORTER                       ON
         MAGNUM_WITH_ANYSCENEIMPORTER                       OFF
         MAGNUM_WITH_ASSIMPIMPORTER                         OFF
         MAGNUM_WITH_ASTCIMPORTER                           OFF
         MAGNUM_WITH_BASISIMPORTER                          OFF
         MAGNUM_WITH_CGLTFIMPORTER                          OFF
         MAGNUM_WITH_DEVILIMAGEIMPORTER                     OFF
         MAGNUM_WITH_DRFLACAUDIOIMPORTER                    OFF
         MAGNUM_WITH_DRMP3AUDIOIMPORTER                     OFF
         MAGNUM_WITH_DRWAVAUDIOIMPORTER                     OFF
         MAGNUM_WITH_FAAD2AUDIOIMPORTER                     OFF
         MAGNUM_WITH_GLTFIMPORTER                           OFF
         MAGNUM_WITH_ICOIMPORTER                            OFF
         MAGNUM_WITH_JPEGIMPORTER                           OFF
         MAGNUM_WITH_JXLIMPORTER                            ON
         MAGNUM_WITH_KTXIMPORTER                            OFF
         MAGNUM_WITH_OBJIMPORTER                            OFF
         MAGNUM_WITH_OPENEXRIMPORTER                        OFF
         MAGNUM_WITH_OPENGEXIMPORTER                        OFF
         MAGNUM_WITH_PNGIMPORTER                            OFF
         MAGNUM_WITH_PRIMITIVEIMPORTER                      OFF
         MAGNUM_WITH_STANFORDIMPORTER                       OFF
         MAGNUM_WITH_STBVORBISAUDIOIMPORTER                 OFF
         MAGNUM_WITH_STLIMPORTER                            OFF
         MAGNUM_WITH_TINYGLTFIMPORTER                       OFF
         MAGNUM_WITH_WAVAUDIOIMPORTER                       OFF
         MAGNUM_WITH_WEBPIMPORTER                           OFF

         MAGNUM_WITH_DDSIMPORTER                            ON
         MAGNUM_WITH_STBIMAGEIMPORTER                       ON
         MAGNUM_WITH_STBTRUETYPEFONT                        ON
         MAGNUM_WITH_TGAIMPORTER                            ON

         MAGNUM_WITH_GL_INFO                                ON
         MAGNUM_WITH_MAGNUMFONT                             OFF
         MAGNUM_WITH_OPENGLTESTER                           ON
         MAGNUM_WITH_SHADERS                                OFF
         MAGNUM_WITH_SHADERTOOLS                            ON

         MAGNUM_WITH_ANYIMAGECONVERTER                      ON
         MAGNUM_WITH_ANYSCENECONVERTER                      OFF
         MAGNUM_WITH_ANYSHADERCONVERTER                     OFF
         MAGNUM_WITH_BASISIMAGECONVERTER                    OFF
         MAGNUM_WITH_DISTANCEFIELDCONVERTER                 OFF
         MAGNUM_WITH_GLSLANGSHADERCONVERTER                 OFF
         MAGNUM_WITH_GLTFSCENECONVERTER                     OFF
         MAGNUM_WITH_IMAGECONVERTER                         ON
         MAGNUM_WITH_JPEGIMAGECONVERTER                     OFF
         MAGNUM_WITH_JXLIMAGECONVERTER                      ON
         MAGNUM_WITH_KTXIMAGECONVERTER                      OFF
         MAGNUM_WITH_MESHOPTIMIZERSCENECONVERTER            OFF
         MAGNUM_WITH_MINIEXRIMAGECONVERTER                  OFF
         MAGNUM_WITH_OPENEXRIMAGECONVERTER                  OFF
         MAGNUM_WITH_PNGIMAGECONVERTER                      OFF
         MAGNUM_WITH_SCENECONVERTER                         OFF
         MAGNUM_WITH_SPIRVTOOLSSHADERCONVERTER              OFF
         MAGNUM_WITH_STANFORDSCENECONVERTER                 OFF
         MAGNUM_WITH_STBRESIZEIMAGECONVERTER                ON
         MAGNUM_WITH_STBTRUETYPEFONT                        OFF
         MAGNUM_WITH_TGAIMAGECONVERTER                      ON

         MAGNUM_WITH_MAGNUMFONTCONVERTER                    OFF
         MAGNUM_WITH_SHADERCONVERTER                        ON
         MAGNUM_WITH_STBDXTIMAGECONVERTER                   ON
         MAGNUM_WITH_STBIMAGECONVERTER                      ON

         MAGNUM_WITH_BULLET                                 OFF
         MAGNUM_WITH_DART                                   OFF
         MAGNUM_WITH_EIGEN                                  OFF
         MAGNUM_WITH_GLM                                    OFF

         MAGNUM_WITH_IMGUI                                  ON
         MAGNUM_WITH_IMGUIINTEGRATION                       ON

         MAGNUM_STBIMAGEIMPORTER_NO_BMP                     ON
         MAGNUM_STBIMAGEIMPORTER_NO_GIF                     ON
         MAGNUM_STBIMAGEIMPORTER_NO_HDR                     ON
         MAGNUM_STBIMAGEIMPORTER_NO_JPEG                    ON
         MAGNUM_STBIMAGEIMPORTER_NO_PIC                     ON
         MAGNUM_STBIMAGEIMPORTER_NO_PNM                     ON
         MAGNUM_STBIMAGEIMPORTER_NO_PSD                     ON
         # Prevent STB competing with Magnum's builtin TgaImporter and TgaImageConverter
         MAGNUM_STBIMAGEIMPORTER_NO_TGA                     ON
         MAGNUM_STBIMAGECONVERTER_NO_BMP                    ON
         MAGNUM_STBIMAGECONVERTER_NO_HDR                    ON
         MAGNUM_STBIMAGECONVERTER_NO_JPEG                   ON
         MAGNUM_STBIMAGECONVERTER_NO_TGA                    ON
    )
    if(MAGNUM_BUILD_PLUGINS_STATIC)
        sets(BOOL
             MAGNUM_WITH_SHADERTOOLS OFF
             MAGNUM_WITH_SHADERCONVERTER OFF
        )
    endif()

    if(WIN32)
    sets(BOOL
         SDL2_DISABLE_INSTALL                               OFF
         SDL2_DISABLE_SDL2MAIN                              ON

         SDL_3DNOW                                          OFF
         SDL_ALTIVEC                                        OFF
         #SDL_ASSEMBLY                                      OFF
         SDL_ATOMIC                                         OFF
         SDL_AUDIO                                          OFF
         SDL_CPUINFO                                        OFF
         SDL_DIRECTX                                        OFF
         SDL_DISKAUDIO                                      OFF
         SDL_DUMMYAUDIO                                     OFF
         SDL_DUMMYVIDEO                                     OFF
         SDL_FILE                                           OFF
         SDL_FILESYSTEM                                     OFF
         SDL_HAPTIC                                         OFF
         SDL_HIDAPI                                         OFF
         SDL_HIDAPI_JOYSTICK                                OFF
         SDL_JOYSTICK                                       OFF
         SDL_LIBC                                           OFF
         SDL_LOADSO                                         ON
         SDL_LOCALE                                         OFF
         SDL_MISC                                           OFF
         #SDL_MMX                                            OFF
         SDL_OPENGL                                         ON
         SDL_OPENGLES                                       OFF
         SDL_POWER                                          OFF
         SDL_RENDER                                         OFF
         SDL_RENDER_D3D                                     OFF
         SDL_SENSOR                                         OFF
         #SDL_SSE                                           OFF
         #SDL_SSE2                                          OFF
         #SDL_SSE3                                          OFF
         #SDL_SSEMATH                                       OFF
         SDL_SYSTEM_ICONV                                   OFF
         SDL_TEST                                           OFF
         SDL_THREADS                                        ON
         SDL_TIMERS                                         OFF
         SDL_VIDEO                                          ON
         SDL_VIRTUAL_JOYSTICK                               OFF
         SDL_VULKAN                                         OFF
         SDL_WASAPI                                         OFF
         SDL_XINPUT                                         OFF
    )
    endif(WIN32)

    if(WIN32)
        sets(BOOL MAGNUM_WITH_WINDOWLESSWGLAPPLICATION ON)
    elseif(APPLE)
        sets(BOOL MAGNUM_WITH_WINDOWLESSCGLAPPLICATION ON)
    elseif(MAGNUM_TARGET_EGL)
        sets(BOOL MAGNUM_WITH_WINDOWLESSEGLAPPLICATION ON)
    else()
        sets(BOOL MAGNUM_WITH_WINDOWLESSGLXAPPLICATION ON)
    endif()
endif()

set(fm-quiet-message 0)

function(message m)
    if(NOT "${fm-quiet-message}" OR "${m}" MATCHES "^(FATAL_ERROR|SEND_ERROR|WARNING)$")
        # Join ARGV# as message() does. Expanding a list would drop ";" inside
        # arguments, and add ";" between arguments inside "[...]".
        set(text "")
        if(ARGC GREATER 1)
            math(EXPR last "${ARGC} - 1")
            foreach(i RANGE 1 ${last})
                string(APPEND text "${ARGV${i}}")
            endforeach()
        endif()
        _message("${m}" "${text}")
    endif()
endfunction()

if(FLOORMAT_SUBMODULE-DEPENDENCIES)
    set(fm-quiet-message ${fm-external-configured})
    sets(PATH IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/imgui")

    function(fm_add_sdl2)
        if(FLOORMAT_SUBMODULE-SDL2)
            unset(CMAKE_C_VISIBILITY_PRESET)
            unset(CMAKE_VISIBILITY_INLINES_HIDDEN)
            set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
            if(MSVC AND NOT SDL_LIBC)
                # SDL strips only /RTC. Without its libc the DLL links -NODEFAULTLIB, so the CRT helpers of -RTC and -guard:cf are missing.
                foreach(flag_var CMAKE_C_FLAGS CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE CMAKE_C_FLAGS_MINSIZEREL CMAKE_C_FLAGS_RELWITHDEBINFO)
                    string(REGEX REPLACE "-RTC[1csu]+|-guard:cf" "" ${flag_var} "${${flag_var}}")
                endforeach()
            endif()
            add_subdirectory(sdl2 SYSTEM)
            # Debug configs build SDL2 shared and SDL2-static doesn't exist there.
            foreach(tgt SDL2 SDL2-static)
                if(TARGET ${tgt})
                    # Drops the software blitters, RLE and YUV. Nothing calls setWindowIcon.
                    target_compile_definitions(${tgt} PRIVATE SDL_LEAN_AND_MEAN=1)
                endif()
            endforeach()
            if(TARGET SDL2-static)
                # Defining the include guard skips SDL_dynapi.h, which #errors on a
                # command-line SDL_DYNAMIC_API. jump_table otherwise roots all of SDL.
                target_compile_definitions(SDL2-static PRIVATE SDL_dynapi_h_ SDL_DYNAMIC_API=0)
            endif()
        endif()
    endfunction()

    function(fm_add_benchmark)
        set(BUILD_SHARED_LIBS 1)
        if(WIN32)
            set(HAVE_STD_REGEX 1)
        endif()
        set(BENCHMARK_ENABLE_TESTING OFF)
        set(BENCHMARK_ENABLE_EXCEPTIONS ON)
        set(BENCHMARK_ENABLE_LTO OFF)
        set(BENCHMARK_ENABLE_WERROR OFF)
        set(BENCHMARK_FORCE_WERROR OFF)
        set(BENCHMARK_ENABLE_INSTALL OFF)
        set(BENCHMARK_ENABLE_DOXYGEN OFF)
        set(BENCHMARK_INSTALL_DOCS OFF)
        set(BENCHMARK_ENABLE_GTEST_TESTS OFF)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -DNDEBUG")
        #add_compile_options(-Wno-error=c2y-extensions)
        add_subdirectory(benchmark SYSTEM)
        install(TARGETS benchmark RUNTIME DESTINATION bin LIBRARY DESTINATION lib)
    endfunction()

    function(fm_add_hwy)
        add_library(hwy INTERFACE)
        if(FLOORMAT_SUBMODULE-HWY)
            # LINK_ONLY keeps floormat-hwy's definitions out of libjxl, which sets its own HWY_DISABLED_TARGETS.
            target_include_directories(hwy SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/highway")
            target_link_libraries(hwy INTERFACE $<LINK_ONLY:floormat-hwy>)
        else()
            target_link_libraries(hwy INTERFACE hwy::hwy)
        endif()
    endfunction()

    function(fm_add_libjxl)
        sets(BOOL
             BUILD_TESTING                  OFF
             PROVISION_DEPENDENCIES         OFF
             JPEGXL_ENABLE_FUZZERS          OFF
             JPEGXL_ENABLE_TOOLS            OFF
             JPEGXL_ENABLE_DOXYGEN          OFF
             JPEGXL_ENABLE_MANPAGES         OFF
             JPEGXL_ENABLE_BENCHMARK        OFF
             JPEGXL_ENABLE_EXAMPLES         OFF
             JPEGXL_BUNDLE_LIBPNG           OFF
             JPEGXL_ENABLE_JNI              OFF
             JPEGXL_ENABLE_TRANSCODE_JPEG   OFF
             JPEGXL_FORCE_SYSTEM_HWY        ON
        )
        if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.4)
            cmake_diagnostic(SET CMD_DEPRECATED IGNORE)
            cmake_diagnostic(SET CMD_AUTHOR IGNORE)
            #cmake_diagnostic(DEMOTE CMD_DEPRECATED IGNORE)
        endif()
        if(POLICY CMP0218)
            cmake_policy(SET CMP0218 OLD)
        endif()
        set(CMAKE_WARN_DEPRECATED OFF) # still needed even with cmake_diagnostic()
        add_subdirectory(libjxl SYSTEM)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x86|i[3-6]86)$"
           AND CMAKE_SIZEOF_VOID_P EQUAL 4
           AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_definitions(jxl_cms PRIVATE SKCMS_HAS_MUSTTAIL=0)
        endif()
    endfunction()

    fm_run_hook(fm-userconfig-external)

    function(fm_add_libs)
        set(fm-quiet-message ${fm-external-configured})
        #if(MAGNUM_BUILD_TESTS OR CORRADE_BUILD_TESTS AND NOT DEFINED CORRADE_TESTSUITE_TEST_TARGET)
        if(CORRADE_BUILD_TESTS AND NOT DEFINED CORRADE_TESTSUITE_TEST_TARGET)
            sets(STRING CORRADE_TESTSUITE_TEST_TARGET corrade-test)
        endif()
        if(FLOORMAT_SUBMODULE-BENCHMARK)
            fm_add_benchmark()
        endif()
        fm_add_sdl2()
        if(MSVC)
            add_compile_options(-GR-)
        else()
            set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-rtti")
        endif()
        fm_add_hwy()
        if(FLOORMAT_SUBMODULE-JXL)
            fm_add_libjxl()
        endif()
        add_subdirectory(fmt SYSTEM)
        # fmt's NEON float formatting assumes little-endian.
        if(CMAKE_CXX_BYTE_ORDER STREQUAL "BIG_ENDIAN")
            target_compile_definitions(fmt PUBLIC FMT_ZMIJ_USE_NEON=0)
        endif()
        add_subdirectory(json SYSTEM)
        add_subdirectory(corrade SYSTEM)
        if(MSVC)
            target_compile_options(CorradeTestSuiteObjects PUBLIC -GR)
            target_compile_options(CorradeTestSuite PUBLIC -GR)
        else()
            target_compile_options(CorradeTestSuiteObjects PUBLIC -frtti)
            target_compile_options(CorradeTestSuite PUBLIC -frtti)
        endif()
        add_subdirectory(magnum SYSTEM)
        if(MSVC)
            foreach(t CorradeTestSuiteObjects MagnumDebugTools MagnumOpenGLTester)
                if(TARGET ${t})
                    get_target_property(opts ${t} COMPILE_OPTIONS)
                    if(opts)
                        list(REMOVE_ITEM opts -GR-)
                        set_target_properties(${t} PROPERTIES COMPILE_OPTIONS "${opts}")
                    endif()
                endif()
            endforeach()
        endif()
        add_subdirectory(magnum-plugins SYSTEM)
        add_subdirectory(magnum-integration SYSTEM)
        target_compile_definitions(MagnumImGuiIntegration PRIVATE MAGNUM_IMGUIINTEGRATION_GL330_ONLY)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang\$|^GNU\$")
            target_compile_options(StbImageImporter PRIVATE -fno-strict-aliasing)
            target_compile_options(StbImageConverter PRIVATE -fno-strict-aliasing)
        endif()
    endfunction()
    fm_add_libs()
    set(fm-quiet-message 0)
endif()

add_subdirectory(swl-variant)
target_compile_definitions(swl-variant INTERFACE -DSWL_VARIANT_NO_CONSTEXPR_EMPLACE -DSWL_VARIANT_NO_STD_HASH)

if(FLOORMAT_SUBMODULE-DEPENDENCIES AND FLOORMAT_SUBMODULE-HWY)
    # No f16: x86 has HWY_HAVE_FLOAT16 only on AVX3_SPR, which is disabled, so those entry points abort.
    set(floormat-hwy-sorts u16 i16 u32 i32 u64 i64 f32 f64 128 kv64 kv128)
    set(floormat-hwy-sources highway/hwy/targets.cc highway/hwy/abort.cc)
    foreach(t ${floormat-hwy-sorts})
        list(APPEND floormat-hwy-sources highway/hwy/contrib/sort/vqsort_${t}a.cc highway/hwy/contrib/sort/vqsort_${t}d.cc)
    endforeach()
    add_library(floormat-hwy STATIC ${floormat-hwy-sources})
    target_include_directories(floormat-hwy SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/highway")
    # Highway's SSE4 also needs AES and PCLMUL. Nothing uses them, and Sandy Bridge Core i3 lacks AES.
    target_compile_definitions(floormat-hwy PUBLIC
        VQSORT_ONLY_STATIC=1
        HWY_WANT_SSE4=1
        HWY_DISABLE_PCLMUL_AES
        "HWY_DISABLED_TARGETS=(HWY_AVX3_ZEN4|HWY_AVX3_DL|HWY_AVX3_SPR|HWY_AVX10_2)"
    )
    # VQSort replaces NaN before sorting. Below AVX3 its check is _mm_cmpunord_ps(v, v),
    # which finite math folds to false.
    fm_no_fast_math(FINITE_MATH_ONLY MSVC SOURCE
        highway/hwy/contrib/sort/vqsort_f32a.cc highway/hwy/contrib/sort/vqsort_f32d.cc
        highway/hwy/contrib/sort/vqsort_f64a.cc highway/hwy/contrib/sort/vqsort_f64d.cc
    )
    # At -Ob0 every Highway op is an out-of-line call. -Ob3 inlines them even under -Od.
    # -O2 would fail against the debug build's -RTCs (D8016).
    if(MSVC)
        target_compile_options(floormat-hwy PRIVATE -Otb3)
    endif()
    # -msse4.2: Highway's ops are always_inline with target("sse4.2"). A caller compiled without it
    # fails to build. MSVC has no target attributes.
    # A universal build compiles every CMAKE_OSX_ARCHITECTURES entry in one clang call.
    if(APPLE AND "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES)
        target_compile_options(floormat-hwy PUBLIC "SHELL:-Xarch_x86_64 -msse4.2")
    elseif(NOT MSVC AND NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64|x86|i[3-6]86)$")
        target_compile_options(floormat-hwy PUBLIC -msse4.2)
    endif()

    # cl.exe never defines __OPTIMIZE__, so Highway assumes a debug build.
    # Defining it makes Highway sort with HeapSort on cl.exe. A copy of shared-inl.h drops that.
    function(fm_hwy_msvc_vqsort)
        set(src "${CMAKE_CURRENT_SOURCE_DIR}/highway/hwy/contrib/sort/shared-inl.h")
        set(dir "${CMAKE_CURRENT_BINARY_DIR}/hwy-msvc")
        set(dst "${dir}/hwy/contrib/sort/shared-inl.h")
        file(READ "${src}" text)
        string(REPLACE "(HWY_COMPILER_MSVC && !HWY_IS_DEBUG_BUILD) ||" "" patched "${text}")
        if(patched STREQUAL text)
            message(FATAL_ERROR "${src} no longer has the MSVC clause")
        endif()
        file(CONFIGURE OUTPUT "${dst}" CONTENT "${patched}" @ONLY NEWLINE_STYLE UNIX)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}")
        target_include_directories(floormat-hwy BEFORE PRIVATE "${dir}")
        target_compile_definitions(floormat-hwy PUBLIC $<$<NOT:$<CONFIG:Debug>>:__OPTIMIZE__>)
    endfunction()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        fm_hwy_msvc_vqsort()
    endif()
else()
    add_library(floormat-hwy INTERFACE)
    target_link_libraries(floormat-hwy INTERFACE hwy::hwy hwy::hwy_contrib)
endif()

if(FLOORMAT_SUBMODULE-DEPENDENCIES)
    if(MSVC)
        target_compile_options(CorradeTestSuiteObjects PRIVATE -EHsc)
    endif()
    fm_run_hook(fm-userconfig-external-post)
endif()

find_package(SDL2 QUIET REQUIRED)
find_package(ImGui QUIET REQUIRED)
set(fm-quiet-message ${fm-external-configured})
find_package(Corrade QUIET REQUIRED)
find_package(Magnum QUIET REQUIRED)
find_package(MagnumPlugins QUIET REQUIRED JxlImporter)
find_package(MagnumIntegration QUIET REQUIRED ImGui)
find_package(HWY QUIET REQUIRED)
find_package(Jxl QUIET REQUIRED GLOBAL)

if(NOT FLOORMAT_SUBMODULE-DEPENDENCIES)
    find_package(fmt QUIET REQUIRED)
endif()

set(fm-quiet-message 0)
sets(INTERNAL fm-external-configured 1)

function(fm_install_library target)
    install(FILES
            $<$<AND:$<TARGET_EXISTS:${target}>,$<STREQUAL:$<TARGET_PROPERTY:${target},TYPE>,SHARED_LIBRARY>>:$<TARGET_FILE:${target}>>
            DESTINATION bin
    )
endfunction()

if(FLOORMAT_SUBMODULE-DEPENDENCIES)
    fm_install_library(fmt::fmt)
    fm_install_library(jxl)
endif()
