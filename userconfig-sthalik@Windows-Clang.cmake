if(CMAKE_BUILD_TYPE MATCHES "^[Dd][Ee][Bb][Uu][Gg]$")
    if(FLOORMAT_ASAN OR FLOORMAT_COVERAGE)
        if(CMAKE_SIZEOF_VOID_P GREATER 4)
            add_compile_options(-O3 -march=native)
        else()
            # 32-bit tests run the instructions 32-bit release builds use.
            add_compile_options(-O3 -march=westmere)
        endif()
    endif()
    if(FLOORMAT_COVERAGE)
        add_definitions(
            -fprofile-instr-generate
            -fcoverage-mapping
        )
        add_link_options(
            -fprofile-instr-generate
            -fcoverage-mapping
        )
    else()
        add_link_options(-Wl,--gc-sections)
    endif()
    add_compile_options(-ffunction-sections -fdata-sections)
    add_link_options(-Wl,--as-needed)
    add_definitions(-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE)
else()
    add_compile_options(-emit-llvm)
    add_compile_options(-fmerge-all-constants -flto=full -fwhole-program-vtables -fforce-emit-vtables)
    add_link_options(-fmerge-all-constants -flto=full -fwhole-program-vtables -fforce-emit-vtables)
    add_link_options(-Wl,--lto-O3)
    add_link_options(-Wl,--gc-sections -Wl,--as-needed -Wl,--icf=all)
    add_compile_options(-Wno-nan-infinity-disabled)
    add_definitions(-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST)
    if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 24)
        add_compile_options(-msmall-int-abi-compat=clang-23) # Avoid redundant argument extensions.
    endif()
    add_compile_options(-fpointer-tbaa)
    add_compile_options(
        #-ffast-math
        #-fno-unsafe-math-optimizations
        #-fdenormal-fp-math=preserve-sign
        -ffp-model=aggressive -ffp-contract=fast
        -fno-honor-infinities -fno-honor-nans
        -fno-math-errno -fno-signed-zeros -fno-trapping-math -fno-rounding-math
        -freciprocal-math -fassociative-math -fapprox-func
        -fcomplex-arithmetic=basic -Wno-overriding-complex-range
    )
    add_link_options(-mdaz-ftz)
    add_compile_options(
        -mtune=generic

        -fstrict-vtable-pointers
        -fstrict-enums
        -fnew-infallible
        #-fno-threadsafe-statics

        #-DNDEBUG
    )
    # Post-link passes. lld only sees -mllvm when it comes through -Wl.
    add_link_options(
        -Wl,-mllvm,-enable-ext-tsp-block-placement
        -Wl,-mllvm,-hot-cold-split
    )
    # Without these, memcpy, memmove and memset calls go through lld's import thunks. Stock LLVM lacks the option.
    include(CheckLinkerFlag)
    check_linker_flag(CXX -Wl,-mllvm,-x86-dllimport-libcalls=memcpy fm_lld_has_x86_dllimport_libcalls)
    if(fm_lld_has_x86_dllimport_libcalls)
        add_link_options(
            -Wl,-mllvm,-x86-dllimport-libcalls=memcpy
            -Wl,-mllvm,-x86-dllimport-libcalls=memmove
            -Wl,-mllvm,-x86-dllimport-libcalls=memset
        )
    endif()
    # Line discriminators for AutoFDO
    add_compile_options(-fdebug-info-for-profiling)
    if(FLOORMAT_PGO STREQUAL "generate" OR FLOORMAT_PGO STREQUAL "cs" OR FLOORMAT_PGO STREQUAL "use") # instrumented PGO, not AutoFDO
        if(NOT FLOORMAT_PGO_PROFDATA)
            set(FLOORMAT_PGO_PROFDATA "${CMAKE_CURRENT_LIST_DIR}/build/pgo.profdata" CACHE FILEPATH "" FORCE)
        endif()
        add_compile_options(-Wno-error=profile-instr-out-of-date -Wno-error=profile-instr-unprofiled
                            -Wno-error=backend-plugin)
        add_compile_options("SHELL:-mllvm -no-pgo-warn-mismatch-comdat-weak=false")
        add_link_options(-Wl,-mllvm,-no-pgo-warn-mismatch-comdat-weak=false)
        # Only cs and use read the file. A generate tree writes counters and ignores it,
        # so following it there rebuilds every object per re-merge for identical codegen.
        if(NOT FLOORMAT_PGO STREQUAL "generate" AND EXISTS "${FLOORMAT_PGO_PROFDATA}")
            # Unread by any source. The compile line is what makes ninja rebuild, and the
            # profile path does not change when run-pgo.sh re-merges in place.
            file(SHA256 "${FLOORMAT_PGO_PROFDATA}" FLOORMAT_PGO_PROFDATA_SHA)
            string(SUBSTRING "${FLOORMAT_PGO_PROFDATA_SHA}" 0 16 FLOORMAT_PGO_PROFDATA_SHA)
            add_compile_options(-DFM_PGO_PROFILE_HASH=0x${FLOORMAT_PGO_PROFDATA_SHA})
        endif()
    endif()
    # Builds profile-cold functions for size: optsize, minsize, optnone, or default for none.
    # The full-LTO post-link pipeline does not contain it, so these must stay on the compile line.
    # Empty builds cold functions with the normal -O3 pipeline. minsize measured 5.81% smaller
    # and 2.73% slower. The MinGW lld link strips the $unlikely suffix off COMDAT sections, so
    # clang's hot/cold split is lost. Ordering is still available: with a profile the objects
    # carry .llvm.call-graph-profile and lld sorts .text by it, and an explicit order file goes
    # through -Wl,--Xlink=-order:@file.
    if(NOT DEFINED FLOORMAT_PGO_COLD)
        set(FLOORMAT_PGO_COLD "" CACHE STRING "")
    endif()
    if(NOT "${FLOORMAT_PGO_COLD}" STREQUAL "")
        add_compile_options("SHELL:-mllvm -pgo-cold-func-opt=${FLOORMAT_PGO_COLD}")
    endif()
    # Integer, LLVM default 45. Applied as a minimum, so anything above 45 does nothing.
    if(NOT "${FLOORMAT_PGO_COLD_INLINE}" STREQUAL "")
        add_compile_options("SHELL:-mllvm -inline-cold-callsite-threshold=${FLOORMAT_PGO_COLD_INLINE}")
    endif()
    # compiler-rt tracks at most 24 values per site (INSTR_PROF_DEFAULT_NUM_VAL_PER_SITE),
    # so a static pool this large cannot run out.
    set(fm_vp_per_site 24)
    if(FLOORMAT_PGO STREQUAL "generate") # IR instrumentation
        add_compile_options(-fprofile-generate "SHELL:-mllvm -vp-counters-per-site=${fm_vp_per_site}")
        add_link_options(-fprofile-generate)
    elseif(FLOORMAT_PGO STREQUAL "cs") # IR instrumentation again, after inlining
        if(EXISTS "${FLOORMAT_PGO_PROFDATA}")
            add_compile_options(-fprofile-use=${FLOORMAT_PGO_PROFDATA} -fcs-profile-generate)
            add_link_options(-fprofile-use=${FLOORMAT_PGO_PROFDATA} -fcs-profile-generate)
            # The cs pass is lowered post-link.
            add_link_options(-Wl,-mllvm,-vp-counters-per-site=${fm_vp_per_site})
            # The runtime reads it but is first loaded after LTO, which would internalize it.
            add_link_options(-Wl,--require-defined=__llvm_profile_filename)
        else()
            message(FATAL_ERROR "FLOORMAT_PGO=cs needs a profile at '${FLOORMAT_PGO_PROFDATA}'; "
                                "run './run-pgo.sh generate' first")
        endif()
    elseif(FLOORMAT_PGO STREQUAL "use") # consume an instrumented profile
        if(EXISTS "${FLOORMAT_PGO_PROFDATA}")
            add_compile_options(-fprofile-use=${FLOORMAT_PGO_PROFDATA})
            add_link_options(-fprofile-use=${FLOORMAT_PGO_PROFDATA})
        else()
            message(STATUS "FLOORMAT_PGO=use: no profile at '${FLOORMAT_PGO_PROFDATA}'; "
                           "train in build/clang-pgo-gen first, then re-run cmake")
        endif()
    elseif(FLOORMAT_PGO STREQUAL "sample") # AutoFDO, sampled from an uninstrumented binary
        if(NOT FLOORMAT_PGO_SAMPLE)
            set(FLOORMAT_PGO_SAMPLE "${CMAKE_CURRENT_LIST_DIR}/build/sample.prof" CACHE FILEPATH "" FORCE)
        endif()
        if(EXISTS "${FLOORMAT_PGO_SAMPLE}")
            add_compile_options(-Wno-error=backend-plugin)
            file(SHA256 "${FLOORMAT_PGO_SAMPLE}" FLOORMAT_PGO_SAMPLE_SHA)
            string(SUBSTRING "${FLOORMAT_PGO_SAMPLE_SHA}" 0 16 FLOORMAT_PGO_SAMPLE_SHA)
            add_compile_options(-DFM_PGO_PROFILE_HASH=0x${FLOORMAT_PGO_SAMPLE_SHA})
            add_compile_options(-fprofile-sample-use=${FLOORMAT_PGO_SAMPLE})
            message(STATUS "FLOORMAT_PGO=sample: using '${FLOORMAT_PGO_SAMPLE}'")
        else()
            message(STATUS "FLOORMAT_PGO=sample: no profile at '${FLOORMAT_PGO_SAMPLE}'; "
                           "trace RELEASE/bin with contrib/xperf-trace.sh, then re-run cmake")
        endif()
    elseif(NOT "${FLOORMAT_PGO}" STREQUAL "")
        message(FATAL_ERROR "FLOORMAT_PGO must be 'generate', 'cs', 'use', 'sample' or empty, "
                            "got '${FLOORMAT_PGO}'")
    endif()
    if(NOT "${FLOORMAT_PGO}" STREQUAL "")
        add_compile_options("SHELL:-mllvm -pgso=false")
        add_link_options(-Wl,-mllvm,-pgso=false)
    endif()
endif()

# TODO use clang-query to find all global and static function-local variables -sh 20250814
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# match varDecl(isStaticLocal())
# match varDecl(hasGlobalStorage(), isStaticDataMember())

if(FLOORMAT_ASAN)
    add_compile_options(-fsanitize=undefined,bounds,address)
    add_link_options(-fsanitize=undefined,bounds,address)

    set(fm_asan_dll "libclang_rt.asan_dynamic-${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}.dll")
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" "-print-file-name=${fm_asan_dll}"
                    OUTPUT_VARIABLE fm_asan_path OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT IS_ABSOLUTE "${fm_asan_path}" OR NOT EXISTS "${fm_asan_path}")
        message(WARNING "can't find ${fm_asan_dll}")
    else()
        foreach(fm_asan_dir "${CMAKE_BINARY_DIR}/${CMAKE_BUILD_TYPE}/bin" "${CMAKE_INSTALL_PREFIX}/bin")
            set(fm_asan_link "${fm_asan_dir}/${fm_asan_dll}")
            if(IS_SYMLINK "${fm_asan_link}")
                file(READ_SYMLINK "${fm_asan_link}" fm_asan_old)
                file(TO_CMAKE_PATH "${fm_asan_old}" fm_asan_old)
                if(fm_asan_old STREQUAL fm_asan_path)
                    continue()
                endif()
                file(REMOVE "${fm_asan_link}")
            elseif(EXISTS "${fm_asan_link}")
                continue()
            endif()
            file(MAKE_DIRECTORY "${fm_asan_dir}")
            file(CREATE_LINK "${fm_asan_path}" "${fm_asan_link}" SYMBOLIC)
        endforeach()
    endif()
    unset(fm_asan_dll)
    unset(fm_asan_path)
    unset(fm_asan_dir)
    unset(fm_asan_link)
    unset(fm_asan_old)
endif()

set(OpenCV_STATIC ON CACHE INTERNAL "" FORCE)
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-x86-release/.")
        sets(PATH OpenCV_DIR "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-x86-release")
    endif()
else()
    if(FLOORMAT_ASAN AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-asan/.")
        sets(PATH OpenCV_DIR "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-asan")
    elseif(CMAKE_BUILD_TYPE MATCHES "^[Dd][Ee][Bb][Uu][Gg]$" AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-debug/.")
        sets(PATH OpenCV_DIR "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-debug")
    elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-release/.")
        sets(PATH OpenCV_DIR "${CMAKE_CURRENT_LIST_DIR}/build/external/opencv/clang-release")
    endif()
endif()

set(CMAKE_INSTALL_MESSAGE NEVER)

# -mavx for the VEX encoding: bitmask.cpp's SSSE3 intrinsics lose the two-operand
# movdqa copies and run 12% faster (20 paired passes).
# -mno-avx2 doesn't imply -mprefer-vector-width=128: without it AVX1 still
# vectorizes float work and struct copies to 256 bits, adding 1.2% to .text and
# making Cover_Aligned and Raycast up to 3% slower on an i5-7600. Copies widen
# only because -mtune=generic replaces x86-64-v2's own tuning, which marks
# unaligned 32-byte access slow. Integer arithmetic stays at 128 bits either way.
# fm-userconfig-post below sets =256 on files where 128-bit copies are hot.
# sse42, avx1 and avx2 exist to measure what each half costs. Nothing ships them.
if(CMAKE_SIZEOF_VOID_P GREATER 4)
    set(FLOORMAT_SIMD "avx128" CACHE STRING "")
    set(_cpu "-march=x86-64-v2")
else()
    # Forced because avx1, avx128 and avx2 add AVX, which Westmere lacks.
    set(FLOORMAT_SIMD "none" CACHE STRING "" FORCE)
    set(_cpu "-march=westmere")
endif()
set_property(CACHE FLOORMAT_SIMD PROPERTY STRINGS none sse42 avx1 avx128 avx2)

if(FLOORMAT_SIMD STREQUAL "avx128")
    set(fm_simd "${_cpu} -mavx -mno-avx2 -mprefer-vector-width=128")
elseif(FLOORMAT_SIMD STREQUAL "avx1")
    set(fm_simd "${_cpu} -mavx -mno-avx2")
elseif(FLOORMAT_SIMD STREQUAL "avx2")
    set(fm_simd "${_cpu} -mavx2 -maes")
elseif(FLOORMAT_SIMD STREQUAL "sse42")
    set(fm_simd "${_cpu}")
elseif(FLOORMAT_SIMD STREQUAL "none")
    if(CMAKE_SIZEOF_VOID_P GREATER 4)
        set(fm_simd "-mpopcnt")
    else()
        set(fm_simd "${_cpu}")
    endif()
else()
    message(FATAL_ERROR "FLOORMAT_SIMD must be 'none', 'sse42', 'avx1', 'avx128' or 'avx2', "
                        "got '${FLOORMAT_SIMD}'")
endif()

sets(STRING
     CMAKE_C_FLAGS "-ggdb -gcolumn-info -gdwarf-aranges"
     CMAKE_C_FLAGS_DEBUG "-fstack-protector-all -mno-avx -mno-avx2 -mno-aes"
     CMAKE_C_FLAGS_RELEASE "${fm_simd} -O3 -fomit-frame-pointer -fno-stack-protector -static"
     CMAKE_EXE_LINKER_FLAGS_DEBUG ""
     CMAKE_SHARED_LINKER_FLAGS_DEBUG ""
)
unset(_cpu)
unset(fm_simd)

sets(STRING
     CMAKE_CXX_FLAGS "${CMAKE_C_FLAGS}"
     CMAKE_CXX_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}"
     CMAKE_CXX_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}"
)

add_definitions(-D_LIBCPP_REMOVE_TRANSITIVE_INCLUDES)

if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 18)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fassume-nothrow-exception-dtor>)
endif()

add_compile_options(
    $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    $<$<CONFIG:Debug>:-fno-optimize-sibling-calls>
    $<$<CONFIG:Debug>:-fasynchronous-unwind-tables>
)

# for building submodule dependencies
function(fm-userconfig-external)
    add_compile_options(
        -Wno-ignored-attributes
        -Wno-unused-function
        -Wno-unused-but-set-variable
        -Wno-error=return-type
    )
    if(NOT CMAKE_BUILD_TYPE MATCHES "^[Dd][Ee][Bb][Uu][Gg]$")
        sets(BOOL
             FLOORMAT_SUBMODULE-SDL2                            ON
             SDL_SHARED                                         OFF
             SDL_STATIC                                         ON
             CORRADE_BUILD_STATIC                               ON
             CORRADE_BUILD_TESTS                                ON
             CORRADE_PLUGINMANAGER_NO_DYNAMIC_PLUGIN_SUPPORT    ON
             MAGNUM_BUILD_PLUGINS_STATIC                        ON
             MAGNUM_BUILD_STATIC                                ON
             MAGNUM_BUILD_TESTS                                 ON
        )
    else()
        sets(BOOL
             FLOORMAT_SUBMODULE-SDL2                            ON
             SDL_SHARED                                         ON
             SDL_STATIC                                         OFF
             CORRADE_BUILD_STATIC                               OFF
             CORRADE_BUILD_TESTS                                ON
             CORRADE_PLUGINMANAGER_NO_DYNAMIC_PLUGIN_SUPPORT    OFF
             MAGNUM_BUILD_PLUGINS_STATIC                        OFF
             MAGNUM_BUILD_STATIC                                OFF
             MAGNUM_BUILD_TESTS                                 ON
        )
    endif()
    sets(STRING CORRADE_TESTSUITE_TEST_TARGET corrade-test)
endfunction()

function(fm-userconfig-external-post)
    # Highway's SSE4 also needs AES and PCLMUL. Nothing uses them, and Sandy Bridge Core i3 lacks AES.
    foreach(t jxl_dec-obj jxl_enc-obj jxl_cms)
        if(TARGET ${t})
            target_compile_definitions(${t} PRIVATE HWY_DISABLE_PCLMUL_AES)
            target_compile_options(${t} PRIVATE -mprefer-vector-width=256)
        endif()
    endforeach()
endfunction()

# for test_app sources only
function(fm-userconfig-src)
    add_compile_options(-Wall -Wextra -Wpedantic -Wno-old-style-cast -Wno-padded -Weverything)
    add_compile_options(
        -Wno-c++98-compat
        -Wno-c++20-compat
        -Wno-c++98-compat-pedantic
        -Wno-logical-op-parentheses
        -Wno-undefined-func-template
        -Wno-switch-enum
        -Wno-covered-switch-default
        -Wno-old-style-cast
        -Wno-implicit-int-float-conversion
        -Wno-shadow-field-in-constructor
        -Wno-shadow-field
        -Wno-shadow
        -Wno-ctad-maybe-unsupported
        -Wno-documentation-unknown-command
        -Wno-documentation
        -Wno-reserved-identifier
        -Wno-zero-length-array
        -Wno-unsafe-buffer-usage
        -Wno-bitwise-op-parentheses
        -Wno-weak-vtables
        -Wno-c99-compat
        -Wno-switch-default
        -Wno-lifetime-safety-cross-tu-suggestions
        -Wno-lifetime-safety-intra-tu-suggestions
    )
    if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 24)
        add_compile_options(
            -Wno-lifetime-safety-experimental-field-origin-escape
            -Wno-lifetime-safety-experimental-invalidation
        )
    endif()
    add_compile_options(
        -Werror
        -Wno-error=float-equal          
        -Wno-error=unused-parameter
        -Wno-error=unused-private-field
        -Wno-error=unused-variable
        -Wno-error=unused-function
        -Wno-error=unused-template
        -Wno-error=unused-member-function
        -Wno-error=unused-macros
        -Wno-error=alloca
        -Wno-error=double-promotion
        -Wno-error=ambiguous-reversed-operator
        -Wno-error=comma
        -Wno-error=weak-vtables
        -Wno-error=unreachable-code
        -Wno-error=unused-command-line-argument
        -Wno-error=switch-default
        #-Wno-error=switch
        -Wno-error=global-constructors
        -Wno-error=exit-time-destructors
        -Wno-error=nrvo
        -Wno-error=missing-noreturn
        -Wno-error=lifetime-safety-cross-tu-suggestions
        -Wno-error=lifetime-safety-intra-tu-suggestions
    )
    add_compile_options(
        #-Wglobal-constructors
        -Wno-global-constructors
        #-Wexit-time-destructors
        -Wno-exit-time-destructors
    )
    if(CMAKE_BUILD_TYPE MATCHES "^[Dd][Ee][Bb][Uu][Gg]$")
        add_compile_options(-ftime-trace)
    endif()
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-Xclang -flifetime-safety-inference>")
    #add_link_options(-Wl,-mllvm,-pass-remarks=wholeprogramdevirt)
    if(FLOORMAT_ASAN)
        # See userconfig-runner@Linux-GNU.cmake. Clang fills 0xAA.
        add_compile_options(-ftrivial-auto-var-init=pattern)
    endif()

    if(FLOORMAT_COVERAGE)
        sets(BOOL
             FLOORMAT_SUBMODULE-SDL2                            ON
             SDL_SHARED                                         OFF
             SDL_STATIC                                         ON
             CORRADE_BUILD_STATIC                               ON
             MAGNUM_BUILD_PLUGINS_STATIC                        ON
             MAGNUM_BUILD_STATIC                                ON
        )
    endif()
endfunction()

# Under full LTO a struct copy is compiled in the function it is inlined into, so these are
# the files of those functions. Source properties reach only targets of the directory that
# sets them. TARGET_DIRECTORY needs the target to exist, and this hook also runs from
# external/, before src/ is added.
function(fm-userconfig-post)
    if(NOT TARGET floormat OR NOT (floormat-amd64 OR floormat-x86))
        return()
    endif()
    set(opts -mprefer-vector-width=256)
    set(srcs src/spritebatch.cpp src/chunk-scenery.cpp)
    foreach(f IN LISTS srcs ITEMS bench/spritebatch.cpp)
        if(NOT EXISTS "${CMAKE_SOURCE_DIR}/${f}")
            message(FATAL_ERROR "${f} not found")
        endif()
    endforeach()
    set_property(SOURCE ${srcs} TARGET_DIRECTORY floormat APPEND PROPERTY COMPILE_OPTIONS ${opts})
    if(TARGET floormat-benchmark_o)
        set_property(SOURCE bench/spritebatch.cpp TARGET_DIRECTORY floormat-benchmark_o
                     APPEND PROPERTY COMPILE_OPTIONS ${opts})
    endif()
endfunction()
