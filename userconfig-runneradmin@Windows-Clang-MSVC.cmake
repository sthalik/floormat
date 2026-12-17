set(CMAKE_INSTALL_MESSAGE NEVER)
sets(STRING
     CMAKE_BUILD_TYPE Debug
     CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL
)
if(NOT "$ENV{opencv_tag}" STREQUAL "")
    sets(PATH OpenCV_DIR "${CMAKE_CURRENT_LIST_DIR}/artifacts/opencv/$ENV{opencv_tag}/windows-x64")
    sets(BOOL OpenCV_STATIC ON)
endif()
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-clang:-fdenormal-fp-math=preserve-sign>)
add_definitions(-D_MSVC_STL_HARDENING=1)
function(fm-userconfig-src)
    add_compile_options(-W4)
endfunction()

# Six -Otb3 vqsort compiles at once can exceed the runner's commit limit (C1002).
function(fm-userconfig-post)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS floormat-hwy=3)
    set_property(TARGET floormat-hwy PROPERTY JOB_POOL_COMPILE floormat-hwy)
endfunction()
