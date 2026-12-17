#!/bin/bash
# Fails when the g++ in $1 miscompiles tests/*.cpp at some SVE vector length, as GCC 16.2 without patches/ does.
set -euo pipefail

prefix=${1:-/opt/aarch64_be-sysroot}
test_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/tests
qemu=${QEMU:-qemu-aarch64_be}
work_dir=$(mktemp -d)
trap 'rm -rf "$work_dir"' EXIT

num_failed_runs=0
for src in "$test_dir"/*.cpp; do
    for vector_bits in 128 256 512; do
        exe=$work_dir/$(basename "$src" .cpp)-$vector_bits
        "$prefix/bin/aarch64_be-none-linux-gnu-g++" -std=c++26 -O2 -march=armv8.2-a+sve \
            -msve-vector-bits=$vector_bits -static "$src" -o "$exe"
        qemu_cpu=max,sve$vector_bits=on,sve-default-vector-length=$((vector_bits / 8))
        if ! output=$("$qemu" -cpu "$qemu_cpu" "$exe"); then
            echo "$(basename "$src") fails at $vector_bits-bit SVE: ${output//$'\n'/; }" >&2
            num_failed_runs=$((num_failed_runs + 1))
        fi
    done
done
[ $num_failed_runs -eq 0 ] && echo "tests/*.cpp pass at 128, 256 and 512-bit SVE"
