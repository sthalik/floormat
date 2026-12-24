#!/bin/sh
# Writes into <dir> the traces floormat-benchmark replays with FLOORMAT_ALLOC_TRACE_DIR=<dir>.
# Recording floormat's own needs a display, and json_atlas_defs needs a build with fm_ALLOC_TRACE_SHIM=1.
set -eu

print_usage_and_exit() {
    echo "usage: $0 [-k] [<dir> [<floormat build dir>]]" >&2
    echo "  -k, --keep-going  go on with the next trace after a failure" >&2
    echo "<dir> defaults to \$FLOORMAT_ALLOC_TRACE_DIR. Run again to resume an interrupted download." >&2
    exit 64
}

keep_going=0
for arg do
    shift
    case $arg in
    -k|--keep-going) keep_going=1 ;;
    -*) print_usage_and_exit ;;
    *) set -- "$@" "$arg" ;;
    esac
done
out=${1:-${FLOORMAT_ALLOC_TRACE_DIR-}}
build=${2-}
if [ $# -gt 2 ] || [ -z "$out" ]; then
    print_usage_and_exit
fi
src=$(cd "$(dirname "$0")/.." && pwd)
downloads=$out/downloads
if [ ! -d "$out" ]; then
    mkdir -p "$out"
    printf '*/\n*\n' > "$out/.gitignore"
fi
mkdir -p "$downloads"
status=0

handle_failure() {
    status=1
    [ $keep_going -eq 1 ] || exit 1
}

file_bytes() {
    if [ -f "$1" ]; then echo $(($(wc -c < "$1"))); else echo 0; fi
}

is_file_complete() {
    if [ "$(file_bytes "$1")" -ne "$2" ]; then
        echo "$1: $(file_bytes "$1") bytes, expected $2" >&2
        return 1
    fi
}

# fetch_trace <trace> <trace's bytes> <url> <download's bytes>
fetch_trace() {
    [ "$(file_bytes "$1")" -ne "$2" ] || return 0
    download=$downloads/${3##*/}
    if [ "$(file_bytes "$download")" -gt "$4" ]; then
        rm -f "$download"
    fi
    # curl -C - fails on a complete file.
    if [ "$(file_bytes "$download")" -ne "$4" ]; then
        echo "$3" >&2
        curl -fL --retry 3 -C - -o "$download" "$3" || return 1
        is_file_complete "$download" "$4" || return 1
    fi
    python3 -I "$src/contrib/convert-alloc-trace.py" "$download" "$1" || return 1
    is_file_complete "$1" "$2" || return 1
    rm -f "$download"
}

# fetch_traces <prefix of the trace names> <url> <extension>
# Each input line holds a name, the download's bytes and the trace's bytes.
fetch_traces() {
    while read -r name download_bytes trace_bytes; do
        trace=$out/$1_$(echo "$name" | tr - _).trace
        fetch_trace "$trace" "$trace_bytes" "$2/$name$3" "$download_bytes" || handle_failure
    done
}

github=https://raw.githubusercontent.com

# The same files as AOSP's system/extras at fc2494a2abd7, whose server can't resume a download.
lineage=$github/LineageOS/android_system_extras/6c3cb894940296ad296cf0309d15d5d8123a88f8
fetch_traces android "$lineage/memory_replay/traces" .zip <<EOF
angry_birds2 27375861 322568192
camera 9622035 153221696
candy_crush_saga 27847350 383996416
gmail 12189897 141378496
maps 8784596 108605344
photos 9184675 100874112
pubg 7860330 87698880
surfaceflinger 4043232 78567648
system_server 34244259 413605280
systemui 1879288 25155104
youtube 6799540 94379104
EOF

webkit=$github/WebKit/WebKit/8e78751b47200105b5533f13fdf31339351c1b21
fetch_traces webkit "$webkit/PerformanceTests/MallocBench/MallocBench" .ops <<EOF
facebook 53081016 70774688
flickr_memory_warning 18527784 24703712
reddit_memory_warning 9192336 12256448
theverge_memory_warning 22609824 30146432
EOF

# The traces for CMU's malloc lab that are named after programs and free over three quarters of their buffers.
fetch_traces malloclab "$github/mindbergh/malloc/88e0298cffb73b05a41b9d6e2d0545132f8f648a/traces" .rep <<EOF
firefox-reddit 916995 3193728
freeciv 521138 1762944
pulseaudio 56849 219840
EOF

# The first 2000000 calls of three mimalloc-bench programs.
group7=$github/RacerGaming173/CE-6320-Group7-Project/289cb7daca1efb0e11decb9d95892b771118d89e
fetch_traces mimalloc_bench "$group7/traces" .trace.gz <<EOF
cfrac 1348185 64000000
espresso 4126943 64000000
redis 2591966 64000000
EOF

rmdir "$downloads" 2> /dev/null || true

if [ -n "$build" ]; then
    if [ "$(uname -s)" != Linux ]; then
        echo "recording floormat's traces needs LD_PRELOAD on Linux" >&2
        exit 1
    fi
    cmake --build "$build" --target install || exit 1
    cmake --build "$build" --target floormat-benchmark-alloc-trace-shim || exit 1
    shim=$(find "$build" -name libfloormat-benchmark-alloc-trace-shim.so | head -n 1)
    FLOORMAT_ALLOC_TRACE_DIR=$out LD_PRELOAD=$shim "$build/install/bin/floormat-benchmark" \
        --benchmark_filter='^Slab_RecordTrace/' || handle_failure
    for name in world_load_proto_31 world_load_proto_32 world_load_proto_32_copy_4 world_load_generated \
                world_save_proto_32 world_save_proto_32_copy_4 world_save_generated world_create_generated \
                json_atlas_defs critter_cover_chase; do
        bytes=$(file_bytes "$out/$name.trace")
        if [ "$bytes" -eq 0 ] || [ $((bytes % 32)) -ne 0 ]; then
            echo "$out/$name.trace: $bytes bytes" >&2
            handle_failure
        fi
    done
fi
exit $status
