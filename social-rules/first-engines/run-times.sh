#!/bin/bash
# usage: [cpu=N] run-times.sh, with clang++ in PATH
# Prints samples in ns per run of the rule, for 128 new claims (a) or one new friendship among 4096 claims (b).
cd "$(dirname "$0")" && directory=$(mktemp -d) || exit
for source in time-*.cpp; do
    clang++ -std=c++26 -fno-rtti -O2 -Wno-missing-braces -Wno-undefined-internal "$source" -o "$directory/${source%.cpp}" &
done; wait
for round in 1 2 3; do for source in time-*.cpp; do for case in a b; do
    echo "$source $case: $(taskset -c "${cpu:-1}" "$directory/${source%.cpp}" $case || echo FAILED)"
done; done; done
