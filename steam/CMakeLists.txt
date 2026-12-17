add_library(floormat-steam OBJECT steam.cpp)
target_link_libraries(floormat-steam PUBLIC Corrade::Containers Corrade::Utility Magnum::Magnum PRIVATE floormat-common advapi32 shell32)
