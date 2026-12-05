#!/usr/bin/env python3
"""Pack a TrueType (.ttf) CJK font with the 16-byte M5FN header for the Tab5 cjk_font partition."""

import argparse
import os
import struct
import sys

MAX_PARTITION_SIZE = 0x880000  # 8.5 MiB (matches partitions.csv)


def main() -> int:
    parser = argparse.ArgumentParser(description="Pack a TTF font for the M5Tab5 cjk_font partition.")
    parser.add_argument("input_ttf", help="Path to input .ttf font file (e.g., NotoSansSC or HarmonyOS Sans SC)")
    parser.add_argument("-o", "--output", default="cjk_font.bin", help="Output binary path (default: cjk_font.bin)")
    args = parser.parse_args()

    with open(args.input_ttf, "rb") as f:
        data = f.read()

    total = 16 + len(data)
    if total > MAX_PARTITION_SIZE:
        print(f"Error: font ({total} bytes) exceeds cjk_font partition ({MAX_PARTITION_SIZE} bytes)", file=sys.stderr)
        return 1

    hdr = struct.pack("<4sIII", b"M5FN", len(data), 0, 0)
    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(hdr)
        f.write(data)

    print(f"Packed {args.output} ({total} bytes, TTF={len(data)} bytes)")
    print(f"Flash with: python -m esptool --chip esp32p4 -p COM3 -b 921600 write_flash 0x620000 {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
