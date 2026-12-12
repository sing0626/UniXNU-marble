#!/usr/bin/env python3
"""Fetch the marbleautotest log from a phone in recovery (root adb) and print it.

The kernel writes it into userdata at MARBLE_LOG_OFFSET (marble_autotest.h):
a 4096-byte header ("MARBLELOG1", u32 length at 16, u32 sequence at 20, LE)
followed by the text. Read-only on the phone: one dd of 2 MiB + 4 KiB.
"""
import argparse, struct, subprocess, sys

OFFSET = 0x400000000 + 0x4000000
HEADER, MAX = 4096, 0x200000

def parse(blob):
    if blob[:10] != b'MARBLELOG1':
        raise SystemExit('no MARBLELOG1 header (log never flushed?)')
    length, sequence = struct.unpack('<II', blob[16:24])
    if length > MAX:
        raise SystemExit(f'bad length {length}')
    return sequence, blob[HEADER:HEADER + length]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--serial', required=True)
    ap.add_argument('--adb', default='adb')
    ap.add_argument('--out', help='also save the text here')
    a = ap.parse_args()
    cmd = f'dd if=/dev/block/by-name/userdata bs=4096 skip={OFFSET // 4096} count={(HEADER + MAX) // 4096} 2>/dev/null'
    blob = subprocess.run([a.adb, '-s', a.serial, 'exec-out', cmd], check=True, capture_output=True).stdout
    sequence, text = parse(blob)
    if a.out:
        open(a.out, 'wb').write(text)
    sys.stdout.write(f'# sequence {sequence}, {len(text)} bytes\n')
    sys.stdout.buffer.write(text)

if __name__ == '__main__':
    main()
