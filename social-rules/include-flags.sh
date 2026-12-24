# Sourced by the other scripts. Set floormat=CHECKOUT first, with a configured CHECKOUT/build/clang-release.
: "${floormat:?}"
include_flags="-DFLOORMAT_64 -DFM_NO_DEBUG3 -I$floormat -I$floormat/include"
for library in corrade magnum
do
    include_flags="$include_flags -isystem $floormat/external/$library/src -isystem $floormat/build/clang-release/external/$library/src"
done
# For programs that get linked. The checks of ArrayView and HeapArray print through these.
linked_files="-include Corrade/Utility/Macros.h $floormat/compat/assert.cpp $(ls "$floormat"/build/clang-release/R*/lib/libCorradeUtility.a | head -1)"
