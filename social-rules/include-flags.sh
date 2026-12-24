# Sourced by the other scripts. Set floormat=CHECKOUT first, with a configured CHECKOUT/build/clang-release.
: "${floormat:?}"
include_flags="-DFLOORMAT_64 -DFM_NO_DEBUG3 -I$floormat -I$floormat/include"
for library in corrade magnum
do
    include_flags="$include_flags -isystem $floormat/external/$library/src -isystem $floormat/build/clang-release/external/$library/src"
done
warning_source="-include Corrade/Utility/Macros.h $floormat/compat/assert.cpp" # for programs that get linked
