#!/usr/bin/env python3
"""Saves a screenshot of the PaperS3 terminal (what is drawn, before the e-ink waveform).

    python3 host/ptshot.py [PORT] [-o shot.png]
"""
import argparse
import glob
import sys
import time

import serial
from PIL import Image


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?")
    ap.add_argument("-o", "--out", default="ptshot.png")
    args = ap.parse_args()
    port = args.port or (sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*")) or [None])[0]
    if not port:
        sys.exit("no PaperS3 USB serial port found")
    s = serial.Serial(port, 115200, timeout=0.2)
    s.reset_input_buffer()
    s.write(b"\x00S")
    buf, deadline = b"", time.monotonic() + 10
    while b"PTSHOT" not in buf:
        buf += s.read(4096)
        if time.monotonic() > deadline:
            sys.exit("no screenshot received")
    buf = buf[buf.index(b"PTSHOT") + 6:]
    while len(buf) < 4:
        buf += s.read(4)
    w, h = int.from_bytes(buf[0:2], "little"), int.from_bytes(buf[2:4], "little")
    need, data = w * h // 2, buf[4:]
    while len(data) < need:
        chunk = s.read(65536)
        if not chunk and time.monotonic() > deadline + 10:
            sys.exit(f"truncated: {len(data)}/{need}")
        data += chunk
    px = bytearray()
    for b in data[:need]:
        px += bytes(((b >> 4) * 17, (b & 15) * 17))
    Image.frombytes("L", (w, h), bytes(px)).save(args.out)
    print(args.out)


if __name__ == "__main__":
    main()
