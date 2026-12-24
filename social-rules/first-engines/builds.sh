cd "$(dirname "$0")"; F="-std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal"
S="-fsanitize=undefined,bounds,address -fno-omit-frame-pointer -fno-optimize-sibling-calls"
for k in release debug; do O="-O3 -ggdb"; [ $k = debug ] && O="$O $S"
for n in build-list-engine-only build-interpreted build-compiled build-list-new build-list-checked build-list-old; do printf "build %s %s" $k $n
for i in 1 2 3; do s=$EPOCHREALTIME; taskset -c 6 timeout 90 clang++ $F $O -c $n.cpp -o $n.o 2> $n.log || printf " FAILED"; e=$EPOCHREALTIME; printf " %d" $(( (${e/./} - ${s/./}) / 1000 )); done; echo " ms"; grep -m2 error $n.log; done; done
