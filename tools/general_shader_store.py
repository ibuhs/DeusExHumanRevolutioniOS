#!/usr/bin/env python3
"""Reduces a recorded shader store to what a first launch must build.

usage: general_shader_store.py STORE_DIR OUT_DIR XXHASH_DIR

The renderer records a pipeline again for each combination of "finite multiply" facts its draws had
proven, often two or three times the same shader pair and constants. It never has to wait for those:
with the pair's general variant built, it draws with that and builds the exact one behind the draws
(metal-driver/patches/pipeline-cache.patch). This writes one record per group, with the facts and the
finite_multiply_one_sided flag cleared, which makes the renderer build the general variant in its
place. XXHASH_DIR is the folder of xxhash.h in a XeniOS checkout (third_party/xxhash)."""
import ctypes
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HEADER, RECORD = 12, 972
FINITE = slice(8 + 80, 8 + 96)  # vertex_finite_multiply_state, pixel_finite_multiply_state
FLAGS = 8 + 960
ONE_SIDED = 0x8000


def make_hash(folder):
    with tempfile.TemporaryDirectory() as build:
        source, library = os.path.join(build, "xxh.c"), os.path.join(build, "xxh.dylib")
        Path(source).write_text('#define XXH_INLINE_ALL\n#include "xxhash.h"\n'
                                "unsigned long long h(const void* p, unsigned long n) { return XXH3_64bits(p, n); }\n")
        subprocess.run(["cc", "-O2", "-shared", "-I", folder, "-o", library, source], check=True)
        function = ctypes.CDLL(library).h
    function.restype, function.argtypes = ctypes.c_ulonglong, [ctypes.c_char_p, ctypes.c_ulong]
    return lambda data: function(bytes(data), len(data))


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    store, out, digest = Path(sys.argv[1]), Path(sys.argv[2]), make_hash(sys.argv[3])
    out.mkdir(parents=True, exist_ok=True)
    for path in sorted(store.glob("*.metal.xpso")):
        data = path.read_bytes()
        records = [data[o:o + RECORD] for o in range(HEADER, len(data) - RECORD + 1, RECORD)]
        for record in records:
            if struct.unpack_from("<Q", record)[0] != digest(record[8:]):
                sys.exit(f"{path.name}: a record's hash does not match; another layout?")
        general = {}
        for record in records:
            body = bytearray(record)
            body[FINITE] = bytes(16)
            struct.pack_into("<I", body, FLAGS, struct.unpack_from("<I", body, FLAGS)[0] & ~ONE_SIDED)
            body = bytes(body[8:])
            general.setdefault(body, struct.pack("<Q", digest(body)) + body)
        (out / path.name).write_bytes(data[:HEADER] + b"".join(general.values()))
        print(f"{path.name}: {len(records)} pipelines, {len(general)} general ones")
    for path in store.glob("*.xsh"):
        shutil.copy(path, out)


if __name__ == "__main__":
    main()
