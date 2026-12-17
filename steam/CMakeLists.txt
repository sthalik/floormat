add_library(floormat-steam OBJECT steam.cpp)
target_link_libraries(floormat-steam PUBLIC Corrade::Containers Corrade::Utility Magnum::Magnum PRIVATE floormat-common advapi32 shell32)

add_executable(floormat-steam-cli EXCLUDE_FROM_ALL
               ../contrib/steam-cli.cpp ../compat/assert.cpp ../compat/abort-behavior.cpp ../compat/atomic.cpp)
target_link_libraries(floormat-steam-cli PRIVATE floormat-steam floormat-common Magnum::Magnum)
