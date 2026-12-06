#!/usr/bin/env python3
"""Use this computer's keyboard as the PaperS3 terminal's keyboard (over USB serial).

    python3 host/ptkeys.py [PORT]          # Ctrl-] quits

Puts the local terminal in raw mode and forwards every key byte as is (arrows, Ctrl keys, etc.).
Anything the PaperS3 prints on USB serial (e.g. the output of `pubkey`) is shown here.

    python3 host/ptkeys.py [PORT] --send "line" [--send "line" ...]

sends the given lines (each followed by Enter) and exits, for scripting the local console.
"""
import argparse
import glob
import os
import select
import sys
import termios
import time
import tty

import serial


def default_port():
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*"))
    if not ports:
        sys.exit("no PaperS3 USB serial port found")
    return ports[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?")
    ap.add_argument("--send", action="append", help="send this line + Enter, then exit (repeatable)")
    ap.add_argument("--wait", type=float, default=1.0, help="seconds to show output after --send")
    args = ap.parse_args()
    s = serial.Serial(args.port or default_port(), 115200, timeout=0)

    if args.send:
        for line in args.send:
            s.write(line.encode() + b"\r")
            time.sleep(0.3)
        end = time.monotonic() + args.wait
        while time.monotonic() < end:
            data = s.read(4096)
            if data:
                sys.stdout.write(data.decode(errors="replace"))
                sys.stdout.flush()
            time.sleep(0.05)
        return

    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd)
    print("forwarding keys to the PaperS3 - Ctrl-] quits\r")
    try:
        tty.setraw(fd)
        while True:
            r, _, _ = select.select([fd, s.fileno()], [], [], 0.5)
            if fd in r:
                data = os.read(fd, 1024)
                if b"\x1d" in data:  # Ctrl-]
                    break
                s.write(data)
            if s.fileno() in r:
                out = s.read(4096)
                if out:
                    os.write(sys.stdout.fileno(), out.replace(b"\n", b"\r\n").replace(b"\r\r\n", b"\r\n"))
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old)
        print()


if __name__ == "__main__":
    main()
