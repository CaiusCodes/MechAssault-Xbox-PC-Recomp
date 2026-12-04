#!/usr/bin/env python3
"""Merges recorded pipeline recipes into config/pipelines.txt, the list the release ships.

The D3D12 renderer records every pipeline a draw makes, with the stage (the area the title was loading) it was first
used in, to <runtime>/shaders/pipelines.bin (sdk/runtime/gpu/d3d12.cpp, "pipeline recipes"). The release brings the
ones recorded playing every area as resources/runtime/pipelines.txt, so that a first visit to an area builds its
pipelines while the area loads instead of freezing as it appears (most of all under Proton on a Steam Deck).

A recipe is render state, the vertex layout, the pixel shader's combiner settings, shader hashes, and where the title
keeps a vertex program (an address and a hash, never the program): no game code or data.

Records already in the text file keep their place; new ones are appended. A file from another recipe version or
record size is refused (the game drops such files too).

usage: export_pipelines.py pipelines.bin [more.bin ...] [-o config/pipelines.txt]
"""
import argparse
import os
import struct
import sys

MAGIC = b"BDPIPES\0"
VERSION = 1  # kRecipeVersion in d3d12.cpp
STAGE_CHARS = 32


def read_bin(path):
    data = open(path, "rb").read()
    if len(data) < 16 or data[:8] != MAGIC:
        sys.exit("{}: not a pipeline recipe file".format(path))
    version, size = struct.unpack_from("<II", data, 8)
    if version != VERSION:
        sys.exit("{}: recipe version {}, this tool writes {}".format(path, version, VERSION))
    body = data[16:]
    return size, [body[i:i + size] for i in range(0, len(body) - size + 1, size)]


def read_text(path, size):
    records = []
    if not os.path.exists(path):
        return records
    header = "BDPIPES {} {}".format(VERSION, size)
    seen_header = False
    for line in open(path, encoding="ascii"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if not seen_header:
            if line != header:
                sys.exit("{}: header '{}', the recordings need '{}'".format(path, line, header))
            seen_header = True
            continue
        rec = bytes.fromhex(line)
        if len(rec) != size:
            sys.exit("{}: a record of {} bytes, expected {}".format(path, len(rec), size))
        records.append(rec)
    return records


def stage(rec):
    return rec[:STAGE_CHARS].split(b"\0")[0].decode("ascii", "replace")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bins", nargs="+")
    ap.add_argument("-o", "--out", default=os.path.join(os.path.dirname(__file__), "..", "config", "pipelines.txt"))
    a = ap.parse_args()
    size = None
    new = []
    for b in a.bins:
        s, recs = read_bin(b)
        if size is not None and s != size:
            sys.exit("{}: records of {} bytes, the others have {}".format(b, s, size))
        size = s
        new += recs
    records = read_text(a.out, size)
    known = set(records)
    added = 0
    for r in new:
        if r not in known:
            known.add(r)
            records.append(r)
            added += 1
    with open(a.out, "w", encoding="ascii", newline="\n") as f:
        f.write("# Pipeline recipes recorded playing every area (tools/export_pipelines.py, d3d12.cpp \"pipeline recipes\")\n")
        f.write("BDPIPES {} {}\n".format(VERSION, size))
        for r in records:
            f.write(r.hex() + "\n")
    stages = {}
    for r in records:
        stages[stage(r)] = stages.get(stage(r), 0) + 1
    print("{}: {} recipes ({} new) in {} stages".format(a.out, len(records), added, len(stages)))
    for name in sorted(stages):
        print("  {:24} {}".format(name, stages[name]))


if __name__ == "__main__":
    main()
