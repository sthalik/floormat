#!/bin/bash
# Fails when the g++ in $1 can't compile or miscompiles tests/*.cpp at some SVE vector length, as GCC 16.2 without
# patches/ does.
set -euo pipefail

prefix=${1:-/opt/aarch64_be-sysroot}
test_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/tests
qemu=${QEMU:-qemu-aarch64_be}
work_dir=$(mktemp -d)
trap 'rm -rf "$work_dir"' EXIT

# Patch 0003 changes code that GCC runs only for loops vectorized with Advanced SIMD vectors.
# tests/sve-masked-store-fre.cpp fails without patch 0005 only with -O3.
flag_sets=("-O2" "-O3" "-O3 --param aarch64-autovec-preference=asimd-only")
num_failed_runs=0
for src in "$test_dir"/*.cpp; do
    for flags in "${flag_sets[@]}"; do
        for vector_bits in 128 256 512; do
            exe=$work_dir/$(basename "$src" .cpp)-$vector_bits
            run="$(basename "$src") with $flags at $vector_bits-bit SVE"
            if ! "$prefix/bin/aarch64_be-none-linux-gnu-g++" -std=c++26 $flags -march=armv8.2-a+sve \
                    -msve-vector-bits=$vector_bits -static "$src" -o "$exe" 2> "$exe.log"; then
                echo "$run doesn't compile: $(grep -m1 error "$exe.log")" >&2
                num_failed_runs=$((num_failed_runs + 1))
                continue
            fi
            qemu_cpu=max,sve$vector_bits=on,sve-default-vector-length=$((vector_bits / 8))
            if ! output=$("$qemu" -cpu "$qemu_cpu" "$exe"); then
                echo "$run fails: ${output//$'\n'/; }" >&2
                num_failed_runs=$((num_failed_runs + 1))
            fi
        done
    done
done
[ $num_failed_runs -eq 0 ] && echo "tests/*.cpp pass at 128, 256 and 512-bit SVE"
