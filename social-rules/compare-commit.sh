cd "$1" || exit 1
. ./include-flags.sh
X="/usr/bin/clang++ $include_flags -std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal"
if [ "$2" = build ]; then
    mkdir insert-each && cp timed-rule.cpp reserve-rows.hpp insert-each/ && cp operator-tree-insert-each.hpp insert-each/operator-tree.hpp
    $X -O1 -g -fsanitize=undefined test-same-rows.cpp $warning_source -o same-rows & $X -O2 -DFORM=2 -DHAS_CHECK=0 insert-each/timed-rule.cpp $warning_source -o t-each &
    $X -O2 -DFORM=2 -DHAS_CHECK=0 timed-rule.cpp $warning_source -o t-merge & wait
    ./same-rows; echo "same rows exit $?"
else
    for scene in a b c; do for exe in t-each t-merge; do
        echo "$exe scene $scene: copy $(taskset -c 1 ./$exe $scene c)"; echo "$exe scene $scene: copy, rule and commit $(taskset -c 1 ./$exe $scene m)"
    done; done
fi
