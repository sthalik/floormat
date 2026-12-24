out=$1
clang=${2:-clang++}
. ./include-flags.sh
check()
{
    log=$out/$1.txt; shift
    timeout 3m $clang $include_flags -std=c++26 -fno-rtti -Wall -Wno-missing-braces -Wno-undefined-internal -fconstexpr-steps=2000000000 \
        -fsyntax-only "$@" > "$log" 2>&1
    echo "$log exit $?, $(grep -c error: "$log") errors, $(wc -l < "$log") lines"
    grep -A3 "error:\|warning:" "$log" | grep -v "^ *|\|^ *[0-9]* |" | cut -c1-330 | head -${LINES_SHOWN:-12}
}
check lisp test-lisp-rules.cpp &
for mistake in 1 2 3 4; do
    check lisp-mistake-$mistake -DMISTAKE=$mistake test-lisp-rules.cpp &
done
check pattern test-stack-pattern.cpp &
check told-by test-told-by.cpp &
for mistake in 1 2 3; do
    check pattern-mistake-$mistake -DMISTAKE=$mistake test-stack-pattern.cpp &
done
wait
