#!/bin/sh
# Writes into <dir> the traces floormat-benchmark replays with FLOORMAT_ALLOC_TRACE_DIR=<dir>.
# Recording floormat's own needs a display, and json_atlas_defs needs a build with fm_ALLOC_TRACE_SHIM=1.
set -eu

aosp_commit=fc2494a2abd7ab21774d03deb09c1362bbb0bba8
aosp_url=https://android.googlesource.com/platform/system/extras/+archive/$aosp_commit/memory_replay/traces.tar.gz

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "usage: $0 <dir> [<floormat build dir>]" >&2
    exit 64
fi
out=$1
build=${2-}
src=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$out"
status=0

check_trace() {
    if [ ! -f "$1" ]; then
        echo "$1: missing" >&2
        status=1
    else
        bytes=$(($(wc -c < "$1")))
        if [ "$bytes" -eq 0 ] || [ $((bytes % 32)) -ne 0 ]; then
            echo "$1: $bytes bytes" >&2
            status=1
        fi
    fi
}

zips=$(mktemp -d)
trap 'rm -rf "$zips"' EXIT
curl -fsSL "$aosp_url" | tar -xzf - -C "$zips"
python3 -I "$src/contrib/memory-replay-to-alloc-trace.py" -o "$out" "$zips"/*.zip

# The converter's output sizes at aosp_commit.
while read -r name expected_bytes; do
    trace=$out/android_$name.trace
    check_trace "$trace"
    if [ -f "$trace" ] && [ $(($(wc -c < "$trace"))) -ne "$expected_bytes" ]; then
        echo "$trace: $(($(wc -c < "$trace"))) bytes, expected $expected_bytes" >&2
        status=1
    fi
done <<EOF
angry_birds2 322568192
camera 153221696
candy_crush_saga 383996416
gmail 141378496
maps 108605344
photos 100874112
pubg 87698880
surfaceflinger 78567648
system_server 413605280
systemui 25155104
youtube 94379104
EOF

if [ -n "$build" ]; then
    if [ "$(uname -s)" != Linux ]; then
        echo "recording floormat's traces needs LD_PRELOAD on Linux" >&2
        exit 1
    fi
    cmake --build "$build" --target install || exit 1
    cmake --build "$build" --target floormat-benchmark-alloc-trace-shim || exit 1
    shim=$(find "$build" -name libfloormat-benchmark-alloc-trace-shim.so | head -n 1)
    FLOORMAT_ALLOC_TRACE_DIR=$out LD_PRELOAD=$shim "$build/install/bin/floormat-benchmark" \
        --benchmark_filter='^Slab_RecordTrace/' || status=1
    for name in world_load_proto_31 world_load_proto_32 world_load_proto_32_copy_4 world_load_generated \
                world_save_proto_32 world_save_proto_32_copy_4 world_save_generated world_create_generated \
                json_atlas_defs critter_cover_chase; do
        check_trace "$out/$name.trace"
    done
fi
exit $status
