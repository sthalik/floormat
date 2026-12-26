#!/usr/bin/env python3
"""Convert a published allocation trace into the .trace file Slab_ReplayTrace reads.

    contrib/convert-alloc-trace.py maps.zip "$FLOORMAT_ALLOC_TRACE_DIR"/android_maps.trace

.zip, .txt  AOSP's system/extras/memory_replay/traces, zipped or not
.ops        WebKit's PerformanceTests/MallocBench
.rep        CMU's malloc lab
.gz         the LD_PRELOAD recorder in github.com/RacerGaming173/CE-6320-Group7-Project

All threads' calls stay in file order, as AOSP's trace_benchmark replays them.
Only AOSP's traces tell threads apart.
"""
import argparse
import gzip
import io
import os
import struct
import sys
import zipfile

# trace_record and its kinds from bench/alloc-trace-record.hpp. The bench reads records in native byte
# order, so the converting host must have the replaying host's endianness.
trace_record = struct.Struct("=QQQIHH")
KIND_MALLOC, KIND_CALLOC, KIND_REALLOC, KIND_FREE = 2, 3, 4, 5


def read_zipped_lines(path):
    with zipfile.ZipFile(path) as z:
        names = [n for n in z.namelist() if not n.endswith("/")]
        if len(names) != 1:
            sys.exit(f"{path}: expected one file in the zip, found {len(names)}")
        with z.open(names[0]) as f:
            yield from io.TextIOWrapper(f, encoding="ascii")


def read_lines(path):
    if path.endswith(".zip"):
        yield from read_zipped_lines(path)
    else:
        with (gzip.open if path.endswith(".gz") else open)(path, "rt", encoding="ascii") as f:
            yield from f


def read_memory_replay(path):
    """Lines are TID: CALL POINTER [ARGS] [START_NS END_NS]."""
    threads, num_threads = {}, 0
    for line_no, line in enumerate(read_lines(path), 1):
        f = line.split()
        if not f:
            continue
        tid, call, ptr = f[0], f[1], int(f[2], 16)
        if call == "thread_done":
            # A later thread can get the same id.
            threads.pop(tid, None)
            continue
        thread = threads.get(tid)
        if thread is None:
            thread = threads[tid] = num_threads
            num_threads += 1
        if call == "malloc":
            yield ptr, 0, int(f[3]), 0, KIND_MALLOC, thread
        elif call == "calloc":
            yield ptr, 0, int(f[3]) * int(f[4]), 0, KIND_CALLOC, thread
        elif call == "memalign":
            yield ptr, 0, int(f[4]), int(f[3]), KIND_MALLOC, thread
        elif call == "realloc":
            yield ptr, int(f[3], 16), int(f[4]), 0, KIND_REALLOC, thread
        elif call == "free":
            yield ptr, 0, 0, 0, KIND_FREE, thread
        else:
            sys.exit(f"{path}:{line_no}: unknown call {call!r}")


# MallocBench and the malloc lab number buffers from 0, which the bench would take for a null pointer.

def read_mallocbench(path):
    """Records are Op in MallocBench's Interpreter.h: opcode, thread, log2 of the alignment, slot, size."""
    with open(path, "rb") as f:
        data = f.read()
    for opcode, _, align_log2, slot, size in struct.iter_unpack("<IHHQQ", data):
        if opcode == 0:
            yield slot + 1, 0, size, 0, KIND_MALLOC, 0
        elif opcode == 1:
            yield slot + 1, 0, 0, 0, KIND_FREE, 0
        elif opcode == 2:
            yield slot + 1, slot + 1, size, 0, KIND_REALLOC, 0
        elif opcode == 3:
            yield slot + 1, 0, size, 1 << align_log2, KIND_MALLOC, 0
        else:
            sys.exit(f"{path}: unknown opcode {opcode}")


def read_malloc_lab(path):
    """After four header lines: a ID SIZE, r ID SIZE, f ID. ID -1 is a null pointer."""
    for line_no, line in enumerate(read_lines(path), 1):
        f = line.split()
        if line_no <= 4 or not f:
            continue
        ptr = int(f[1]) + 1
        if f[0] == "a":
            yield ptr, 0, int(f[2]), 0, KIND_MALLOC, 0
        elif f[0] == "r":
            yield ptr, ptr, int(f[2]), 0, KIND_REALLOC, 0
        elif f[0] == "f":
            yield ptr, 0, 0, 0, KIND_FREE, 0
        else:
            sys.exit(f"{path}:{line_no}: unknown call {f[0]!r}")


def read_alloctrace(path):
    """Lines are a POINTER SIZE, r OLD_POINTER SIZE POINTER, f POINTER."""
    for line_no, line in enumerate(read_lines(path), 1):
        f = line.split()
        ptr = int(f[1], 16)
        if f[0] == "a":
            yield ptr, 0, int(f[2]), 0, KIND_MALLOC, 0
        elif f[0] == "r":
            yield int(f[3], 16), ptr, int(f[2]), 0, KIND_REALLOC, 0
        elif f[0] == "f":
            yield ptr, 0, 0, 0, KIND_FREE, 0
        else:
            sys.exit(f"{path}:{line_no}: unknown call {f[0]!r}")


readers = {
    ".zip": read_memory_replay,
    ".txt": read_memory_replay,
    ".ops": read_mallocbench,
    ".rep": read_malloc_lab,
    ".gz": read_alloctrace,
}


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    p.add_argument("input", help="a .zip, .txt, .ops, .rep or .gz file")
    p.add_argument("output", help="the .trace file to write")
    args = p.parse_args()
    reader = readers.get(os.path.splitext(args.input)[1])
    if not reader:
        p.error(f"{args.input}: unknown format")
    with open(args.output + ".tmp", "wb") as out:
        pack, write = trace_record.pack, out.write
        for record in reader(args.input):
            write(pack(*record))
    os.replace(args.output + ".tmp", args.output)


if __name__ == "__main__":
    main()
