# The MSVC target links no crtfastmath.o, so DAZ and FTZ come from set_fp_mask(),
# which runs on the main thread and on thread-pool workers.
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-clang:-fdenormal-fp-math=preserve-sign>)
add_compile_options(-Wno-nan-infinity-disabled)
