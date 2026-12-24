out=$1
. ./include-flags.sh
check()
{
    log=$out/$1.txt; shift
    timeout 4m clang++ $include_flags -std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal -fconstexpr-steps=2000000000 \
        -fsyntax-only "$@" > "$log" 2>&1
    echo "$log exit $?, $(grep -c error: "$log") errors"
    grep -A3 "error:" "$log" | grep -v "^ *|\|^ *[0-9]* |" | cut -c1-230 | head -9
}
check pattern test-stack-pattern.cpp &
check told-by test-told-by.cpp &
for mistake in 1 2 3; do
    check mistake-$mistake -DMISTAKE=$mistake test-stack-pattern.cpp &
done
wait
