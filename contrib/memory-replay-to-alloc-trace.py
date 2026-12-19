#!/usr/bin/env python3
"""Convert Android memory_replay traces into the .trace files Slab_ReplayTrace reads.

    contrib/memory-replay-to-alloc-trace.py -o "$FLOORMAT_ALLOC_TRACE_DIR" traces/*.zip

The inputs are the zips in AOSP's system/extras/memory_replay/traces, or the text files inside them.
Each becomes android_<name>.trace, with all threads' calls in file order, as trace_benchmark replays them.
"""
import argparse
import io
import os
import struct
import sys
import zipfile

# trace_record and its kinds from bench/alloc-trace-record.hpp. The bench reads records in native byte
# order, so the converting host must have the replaying host's endianness.
trace_record = struct.Struct("=QQQII")
KIND_MALLOC, KIND_CALLOC, KIND_REALLOC, KIND_FREE = 2, 3, 4, 5


def read_trace_lines(path):
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            names = [n for n in z.namelist() if not n.endswith("/")]
            if len(names) != 1:
                sys.exit(f"{path}: expected one file in the zip, found {len(names)}")
            with z.open(names[0]) as f:
                yield from io.TextIOWrapper(f, encoding="ascii")
    else:
        with open(path, encoding="ascii") as f:
            yield from f


def write_trace_records(path, out):
    """Returns the number of records written. Lines are TID: CALL POINTER [ARGS] [START_NS END_NS]."""
    pack, write = trace_record.pack, out.write
    num_records = 0
    for line_no, line in enumerate(read_trace_lines(path), 1):
        f = line.split()
        if not f:
            continue
        call, ptr = f[1], int(f[2], 16)
        if call == "malloc":
            write(pack(ptr, 0, int(f[3]), 0, KIND_MALLOC))
        elif call == "calloc":
            write(pack(ptr, 0, int(f[3]) * int(f[4]), 0, KIND_CALLOC))
        elif call == "memalign":
            write(pack(ptr, 0, int(f[4]), int(f[3]), KIND_MALLOC))
        elif call == "realloc":
            write(pack(ptr, int(f[3], 16), int(f[4]), 0, KIND_REALLOC))
        elif call == "free":
            write(pack(ptr, 0, 0, 0, KIND_FREE))
        elif call == "thread_done":
            continue
        else:
            sys.exit(f"{path}:{line_no}: unknown call {call!r}")
        num_records += 1
    return num_records


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    p.add_argument("-o", "--output-dir", required=True)
    p.add_argument("traces", nargs="+", help="memory_replay .zip or .txt files")
    args = p.parse_args()
    for path in args.traces:
        name = "android_" + os.path.splitext(os.path.basename(path))[0]
        out_path = os.path.join(args.output_dir, name + ".trace")
        with open(out_path + ".tmp", "wb") as out:
            num_records = write_trace_records(path, out)
        os.replace(out_path + ".tmp", out_path)
        print(f"{out_path}: {num_records} records", file=sys.stderr)


if __name__ == "__main__":
    main()
