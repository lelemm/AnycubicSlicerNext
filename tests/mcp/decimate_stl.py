#!/usr/bin/env python3
"""Tiny stand-in for an external mesh optimiser: vertex-clustering decimation of a binary STL.

Snaps vertices to a grid of `cell` mm, merges vertices in the same cell and drops triangles that collapse.
Used by the MCP end-to-end test to show the export -> modify outside -> replace_object_mesh loop.

usage: decimate_stl.py in.stl out.stl [cell_mm]
"""
import struct
import sys


def main():
    src, dst = sys.argv[1], sys.argv[2]
    cell = float(sys.argv[3]) if len(sys.argv) > 3 else 0.6
    data = open(src, "rb").read()
    n = struct.unpack_from("<I", data, 80)[0]
    if 84 + n * 50 != len(data):
        raise SystemExit("only binary STL is supported")
    out = []
    for i in range(n):
        vals = struct.unpack_from("<12f", data, 84 + i * 50)
        tri = []
        for k in range(3):
            x, y, z = vals[3 + 3 * k: 6 + 3 * k]
            tri.append((round(x / cell) * cell, round(y / cell) * cell, round(z / cell) * cell))
        if len(set(tri)) == 3:
            out.append(tri)
    unique = []
    seen = set()
    for t in out:
        key = tuple(sorted(t))
        if key not in seen:
            seen.add(key)
            unique.append(t)
    with open(dst, "wb") as f:
        f.write(b"decimated by tests/mcp/decimate_stl.py".ljust(80, b" "))
        f.write(struct.pack("<I", len(unique)))
        for a, b, c in unique:
            f.write(struct.pack("<12fH", 0, 0, 0, *a, *b, *c, 0))
    print(f"{n} -> {len(unique)} triangles ({dst})")


if __name__ == "__main__":
    main()
