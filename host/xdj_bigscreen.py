#!/usr/bin/env python3
"""Load the REAL firmware deck screen (dd_draw + font) into the deck's free
DRAM, verify it with an on-deck checksum, then run it via the GD redirect.

Steps: precheck the staging span is unused (0xAA); blast-upload the blob
(~870 words/s); upload a tiny checksum payload into the scratch gap and run it
over the staged region, comparing its sum to the host's (so we never read back
265 KB); then hook GD to the screen entry and run it. The screen payload holds
the CPU over REP redraws -- the stock firmware is frozen meanwhile -- then
returns (rts). GD and the scratch gap are restored; the staging region is left
as-is (verified-unused DRAM, cleared by a power cycle).

Everything is addressed through the P2 uncached alias.
"""
import argparse, struct, sys
from xdj_shell import Shell, uncached

GD_SLOT = 0x08088be4
GD_ORIGINAL = 0x09249376
GD_HANDLER = bytes.fromhex('0b000900')
SENTINEL = 0xB5BBB9CE
MAGIC = 0x4A444631

STAGING = 0x0A900000            # inside the verified 7.4 MB 0xAA free region
SCREEN_MBOX = 0x08080F00        # baked into screen_full.c
PARAMS = 0x08080A00            # checksum arg area: [base, nwords, result]
CKSUM_CODE = 0x08080B00        # checksum payload load/entry
CKSUM_RESULT = 0x08080F80
GAP_LO, GAP_HI = 0x08080A00, 0x08080F84   # scratch span to save/restore


def host_sum(blob):
    s = 0
    for i in range(0, len(blob), 4):
        s = (s + struct.unpack_from('<I', blob, i)[0]) & 0xFFFFFFFF
    return s


def hook_run(shell, entry, timeout):
    gd = uncached(GD_SLOT)
    shell.write_long(gd, entry)
    if shell.read_long(gd) != entry:
        raise RuntimeError('GD hook readback failed')
    old = shell.timeout
    shell.timeout = timeout
    try:
        shell.exchange('GD')
    finally:
        shell.timeout = old
    shell.write_long(gd, GD_ORIGINAL)
    if shell.read_long(gd) != GD_ORIGINAL:
        raise RuntimeError('GD restore failed -- power-cycle the deck')


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--blob', default='payloads/screen_full.bin')
    ap.add_argument('--entry', default='aa90164c', help='screen _start (P2 hex)')
    ap.add_argument('--cksum', default='payloads/checksum.bin')
    ap.add_argument('--device')
    ap.add_argument('--run', action='store_true')
    a = ap.parse_args()

    blob = open(a.blob, 'rb').read()
    if len(blob) % 4:
        blob += b'\x00' * (4 - len(blob) % 4)
    cksum_code = open(a.cksum, 'rb').read()
    if len(cksum_code) % 4:
        cksum_code += b'\x00' * (4 - len(cksum_code) % 4)
    nwords = len(blob) // 4
    staging = uncached(STAGING)
    entry = int(a.entry, 16)
    want = host_sum(blob)

    print(f'blob           {a.blob}  {len(blob)} bytes ({nwords} words)')
    print(f'staging/run    {staging:#010x}..{staging + len(blob) - 1:#010x} (P2, verified-free DRAM)')
    print(f'entry          {entry:#010x}')
    print(f'host checksum  {want:#010x}')
    print(f'screen mailbox {uncached(SCREEN_MBOX):#010x}')
    if not a.run:
        print('\nDry run. Pass --run to upload + verify + execute.')
        return 0

    shell = Shell(a.device, verbose=False)
    gap_orig = None
    try:
        print('\n-- preflight --')
        shell.handshake(b'1.45')
        if shell.read(uncached(GD_SLOT), 4) != struct.pack('<I', GD_ORIGINAL):
            raise RuntimeError('GD pointer not stock; abort')
        if shell.read(uncached(GD_ORIGINAL), 4) != GD_HANDLER:
            raise RuntimeError('GD handler bytes differ; wrong image?')

        print('-- precheck staging region is unused (0xAA) --')
        bad = 0
        for off in range(0, len(blob), 4096):
            if shell.read(staging + off, 16) != b'\xaa' * 16:
                bad += 1
        if bad:
            raise RuntimeError(f'{bad} sampled points in the staging span are not 0xAA; abort')
        print(f'   {len(blob)//4096 + 1} samples across {len(blob)} bytes all 0xAA')

        print('-- save scratch gap --')
        gap_orig = shell.read(uncached(GAP_LO), GAP_HI - GAP_LO)

        print('-- blast-upload blob --')
        import time
        t0 = time.monotonic()
        shell.blast_write(staging, blob)
        print(f'   {nwords} words in {time.monotonic()-t0:.1f}s')

        print('-- verify by on-deck checksum --')
        shell.write_long(uncached(PARAMS + 0), staging)
        shell.write_long(uncached(PARAMS + 4), nwords)
        shell.write_long(uncached(PARAMS + 8), uncached(CKSUM_RESULT))
        shell.write_bytes(uncached(CKSUM_CODE), cksum_code)
        shell.write_long(uncached(CKSUM_RESULT), SENTINEL)
        hook_run(shell, uncached(CKSUM_CODE), timeout=20)
        got = shell.read_long(uncached(CKSUM_RESULT))
        print(f'   deck sum {got:#010x}  host sum {want:#010x}  {"MATCH" if got == want else "MISMATCH"}')
        if got != want:
            raise RuntimeError('checksum mismatch: upload corrupted; not running')

        print('-- run the screen (watch the panel) --')
        shell.write_long(uncached(SCREEN_MBOX), SENTINEL)
        hook_run(shell, entry, timeout=40)
        done = shell.read_long(uncached(SCREEN_MBOX))
        if done == MAGIC:
            print(f'\nSUCCESS: screen payload ran and returned (mailbox {done:#010x}).')
        elif done == SENTINEL:
            raise RuntimeError('mailbox still sentinel: screen payload did not complete')
        else:
            raise RuntimeError(f'mailbox {done:#010x}, expected {MAGIC:#010x}')
        return 0
    finally:
        print('\n-- restore scratch gap + GD --')
        try:
            if gap_orig is not None:
                shell.blast_write(uncached(GAP_LO), gap_orig)
            gd = uncached(GD_SLOT)
            shell.write_long(gd, GD_ORIGINAL)
            ok = shell.read_long(gd) == GD_ORIGINAL
            print('   GD restored' if ok else '   GD RESTORE FAILED -- power-cycle')
        except Exception as exc:
            print(f'   restore error: {exc} -- power-cycle the deck')
        finally:
            shell.close()
        print('   staging region left as-is (unused DRAM); power-cycle to clear')


if __name__ == '__main__':
    sys.exit(main())
