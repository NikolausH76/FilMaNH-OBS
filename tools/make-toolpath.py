#!/usr/bin/env python3
"""Generates test data for the 3D model source: a job folder with 3d.bin (toolpaths in FilMaNH's format) and a
small druck.gcode.3mf holding the filament colours. The model is a made-up twisted hexagonal vase.

    python3 -I tools/make-toolpath.py <data-dir> <number> [--layers 240]

Then set FILMANH_DATA_DIR=<data-dir>; the job is written to <data-dir>/drucke/<number>/.
"""

import argparse
import math
import struct
import zipfile
from pathlib import Path

OUTER, INNER, SURFACE = 0, 1, 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("data_dir")
    ap.add_argument("number", type=int)
    ap.add_argument("--layers", type=int, default=240)
    args = ap.parse_args()

    job = Path(args.data_dir) / "drucke" / str(args.number)
    job.mkdir(parents=True, exist_ok=True)

    cx = cy = 128.0
    height = 0.2
    segs = []  # (x1, y1, z1, x2, y2, z2, kind, filament)
    starts = []
    sides = 6
    steps = 72
    for layer in range(args.layers):
        starts.append(len(segs))
        z = (layer + 1) * height
        frac = layer / max(1, args.layers - 1)
        twist = frac * math.pi / 2
        radius = 22 + 10 * math.sin(frac * math.pi)
        filament = 1 if 0.55 < frac < 0.75 else 0
        for wall, (kind, shrink) in enumerate(((OUTER, 0.0), (INNER, 0.45))):
            pts = []
            for i in range(steps + 1):
                a = 2 * math.pi * i / steps
                # hexagon with rounded corners
                k = math.cos(math.pi / sides) / math.cos((a % (2 * math.pi / sides)) - math.pi / sides)
                r = (radius - shrink) * (0.82 + 0.18 * k)
                pts.append((cx + r * math.cos(a + twist), cy + r * math.sin(a + twist)))
            for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
                segs.append((x1, y1, z, x2, y2, z, kind, filament))
        if layer < 3:  # bottom layers
            for j in range(-10, 11):
                y = cy + j * 2.0
                half = math.sqrt(max(0.0, (radius * 0.8) ** 2 - (j * 2.0) ** 2))
                segs.append((cx - half, y, z, cx + half, y, z, SURFACE, 0))

    xs = [v for s in segs for v in (s[0], s[3])]
    ys = [v for s in segs for v in (s[1], s[4])]
    zs = [v for s in segs for v in (s[2], s[5])]
    out = bytearray(b"FMTP")
    out += struct.pack("<III", 1, len(segs), args.layers)
    out += struct.pack("<6f", min(xs), min(ys), min(zs), max(xs), max(ys), max(zs))
    out += struct.pack("<II", 1, 0)
    out += struct.pack(f"<{len(starts)}I", *starts)
    for s in segs:
        out += struct.pack("<6h", round(s[0] / 0.05), round(s[1] / 0.05), round(s[2] / 0.02),
                           round(s[3] / 0.05), round(s[4] / 0.05), round(s[5] / 0.02))
    out += bytes(s[6] for s in segs)
    out += bytes(s[7] for s in segs)
    (job / "3d.bin").write_bytes(bytes(out))

    slice_info = """<?xml version="1.0" encoding="UTF-8"?>
<config>
  <plate>
    <metadata key="index" value="1"/>
    <filament id="1" type="PLA" color="#2A7DE1" used_m="12.1" used_g="36.2"/>
    <filament id="2" type="PLA" color="#F2B33D" used_m="3.4" used_g="10.1"/>
  </plate>
</config>
"""
    with zipfile.ZipFile(job / "druck.gcode.3mf", "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("Metadata/slice_info.config", slice_info)
    print(f"{job}: {len(segs)} Wege, {args.layers} Schichten")


if __name__ == "__main__":
    main()
