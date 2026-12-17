#!/usr/bin/env python3
"""fbshot.py — convert an R1 framebuffer capture to PNG (stdlib only).

Inputs (auto-detected):
  * PPM P6 as written by `splash shot`          (header "P6 <w> <h>\n255\n" + RGB)
  * raw xrgb capture as `dd if=/dev/fb0`        (480x640, 4 bytes/px, R,G,B,A=0)

Usage:  fbshot.py INPUT [-o OUTPUT.png]
"""
import argparse, struct, sys, zlib

W, H, LL = 480, 640, 1920

def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

def write_png(path, w, h, rgb_rows):
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(b"\x00" + r for r in rgb_rows), 6))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)

def from_ppm(data):
    # parse P6 header (whitespace-separated tokens, comments with #)
    pos, tokens = 0, []
    while len(tokens) < 4:
        while data[pos:pos+1] in (b" ", b"\n", b"\t", b"\r"):
            pos += 1
        if data[pos:pos+1] == b"#":
            while data[pos:pos+1] not in (b"\n", b""):
                pos += 1
            continue
        start = pos
        while data[pos:pos+1] not in (b" ", b"\n", b"\t", b"\r", b""):
            pos += 1
        tokens.append(data[start:pos])
    assert tokens[0] == b"P6", "not a P6 PPM"
    w, h, maxv = int(tokens[1]), int(tokens[2]), int(tokens[3])
    assert maxv == 255, "only 8-bit PPM supported"
    pos += 1  # single whitespace after header
    rows = []
    for y in range(h):
        row = bytearray()
        for x in range(w):
            i = pos + (y * w + x) * 3
            row += data[i:i+3]
        rows.append(bytes(row))
    return w, h, rows

def from_raw(data):
    assert len(data) >= LL * H, f"raw capture too small: {len(data)}"
    rows = []
    for y in range(H):
        base, row = y * LL, bytearray()
        for x in range(W):
            i = base + x * 4
            row += data[i:i+3]
        rows.append(bytes(row))
    return W, H, rows

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("-o", "--output", default=None)
    a = ap.parse_args()
    data = open(a.input, "rb").read()
    if data[:2] == b"P6":
        w, h, rows = from_ppm(data)
    else:
        w, h, rows = from_raw(data)
    out = a.output or (a.input.rsplit(".", 1)[0] + ".png")
    write_png(out, w, h, rows)
    print(f"{out}: {w}x{h} PNG ({len(open(out,'rb').read()):,} B)")

if __name__ == "__main__":
    main()
