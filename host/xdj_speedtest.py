#!/usr/bin/env python3
"""Measure bulk-write throughput to the deck via pipelined LW commands.

Word-by-word with a reply wait per command is ~100 ms/word -- hopeless for a
262 KB screen payload or a 373 KB image. This blasts many LW reports without
waiting for each 'R' reply, draining the IN endpoint periodically so the
device's reply buffer cannot back up and stall its shell task. Integrity is
checked by reading the region back and comparing; the region is restored.

Safe scratch only: the validated 0xFF gap at 0x08080a00.
"""
import argparse, os, select, struct, time
from xdj_shell import Shell, uncached

GAP = 0x08080a00


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--words', type=int, default=256)
    ap.add_argument('--chunk', type=int, default=32, help='reports between drains')
    ap.add_argument('--device')
    ap.add_argument('--run', action='store_true')
    a = ap.parse_args()
    base = uncached(GAP)
    if not a.run:
        print(f'would blast {a.words} words ({a.words*4} bytes) to {base:#x}, chunk {a.chunk}')
        return
    s = Shell(a.device, verbose=False)
    try:
        s.handshake(b'1.45')
        region = a.words * 4
        original = s.read(base, region)
        # deterministic non-0xFF pattern
        data = b''.join(struct.pack('<I', (0xC0DE0000 | i) & 0xFFFFFFFF) for i in range(a.words))

        def drain():
            while select.select([s.fd], [], [], 0)[0]:
                if not os.read(s.fd, 64):
                    break

        drain()
        t0 = time.monotonic()
        sent = 0
        for i in range(a.words):
            cmd = f'{base + i*4:x},{struct.unpack_from("<I", data, i*4)[0]:x}LW'
            raw = cmd.encode('ascii') + b'\r\0'
            rep = b'\0' + raw[:64].ljust(64, b'\0')
            if os.write(s.fd, rep) != len(rep):
                raise OSError('short write')
            sent += 1
            if sent % a.chunk == 0:
                drain()
        # settle, final drain
        end = time.monotonic() + 0.3
        while time.monotonic() < end:
            drain()
        dt = time.monotonic() - t0
        back = s.read(base, region)
        ok = back == data
        bad = sum(1 for j in range(region) if back[j] != data[j])
        print(f'{a.words} words in {dt:.2f}s = {a.words/dt:.0f} words/s = {region/dt/1024:.1f} KiB/s')
        print(f'integrity: {"OK" if ok else f"MISMATCH ({bad}/{region} bytes differ)"}')
        print(f'projected 262 KiB screen payload: {262144/(region/dt):.0f}s; '
              f'373 KiB image: {373240/(region/dt):.0f}s')
    finally:
        try:
            s.write_bytes(base, original)
            print('restored' if s.read(base, len(original)) == original else 'RESTORE FAILED -- power-cycle')
        finally:
            s.close()


if __name__ == '__main__':
    main()
