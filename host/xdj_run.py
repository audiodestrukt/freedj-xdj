#!/usr/bin/env python3
"""Upload a compiled SH-4A blob into the stock firmware's RAM, run it via the
GD command-table redirect, check a mailbox marker, and restore everything.

General form of the proven probe: the blob is entered at its first byte, runs
with the stock calling convention (clobber only caller-saved r0-r7), writes
MAGIC to a mailbox word, and returns (rts) to the stock parser.

Everything is addressed through the P2 uncached alias. The staging region and
the mailbox live in the 0xFF filler gap at 0x08080a00 (verified unused-looking,
restored after). Nothing here writes flash; any mishap needs only a power cycle.
"""
import argparse, struct, sys
import xdj_payload as probe          # MAGIC / SENTINEL only
from xdj_shell import Shell, uncached

GD_SLOT = 0x08088be4
GD_ORIGINAL = 0x09249376
GD_HANDLER_BYTES = bytes.fromhex('0b000900')
MAGIC = probe.MAGIC
SENTINEL = probe.SENTINEL


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('blob', help='raw SH-4A binary, entered at offset 0')
    ap.add_argument('--staging', required=True, metavar='HEX',
                    help='load/run address (P0/physical, 4-byte aligned), e.g. 08080a00')
    ap.add_argument('--mailbox', required=True, metavar='HEX',
                    help='mailbox word address (P0/physical, 4-byte aligned), '
                         'clear of the blob, e.g. 08080a80')
    ap.add_argument('--entry', metavar='HEX',
                    help='entry address to hook GD to (P0/physical); default = staging '
                         '(use when _start is not at the blob base, e.g. with -lgcc helpers)')
    ap.add_argument('--device')
    ap.add_argument('--timeout', type=float, default=20.0, help='per-command wait; must exceed the blob hold')
    ap.add_argument('--run', action='store_true', help='actually upload/hook/run/restore')
    a = ap.parse_args()

    image = open(a.blob, 'rb').read()
    if len(image) % 4:
        image += b'\x00' * (4 - len(image) % 4)      # pad to word for block write
    staging = uncached(int(a.staging, 16))
    mailbox = uncached(int(a.mailbox, 16))
    entry = uncached(int(a.entry, 16)) if a.entry else staging
    gd_slot = uncached(GD_SLOT)

    # Contiguous region covering both the blob and the mailbox word, saved and
    # restored as one span.
    lo = min(staging, mailbox)
    hi = max(staging + len(image), mailbox + 4)
    region_len = hi - lo

    print(f'blob           {a.blob}  {len(image)} bytes')
    print(f'staging/run    {staging:#010x}..{staging + len(image) - 1:#010x}')
    print(f'mailbox        {mailbox:#010x}  magic {MAGIC:#010x} over sentinel {SENTINEL:#010x}')
    print(f'save/restore   {lo:#010x}..{hi - 1:#010x} ({region_len} bytes)')
    print(f'GD pointer     {gd_slot:#010x}: {GD_ORIGINAL:#010x} -> {entry:#010x} (entry)')
    if mailbox >= staging and mailbox < staging + len(image):
        ap.error('mailbox overlaps the blob; choose a mailbox clear of the code')
    if not (staging <= entry < staging + len(image)):
        ap.error('entry is not inside the loaded blob')

    if not a.run:
        print('\nDry run. Pass --run to execute.')
        return 0

    shell = Shell(a.device, timeout=a.timeout)
    hooked = written = False
    original = None
    executed = False
    try:
        print('\n-- preflight --')
        shell.handshake(b'1.45')
        if shell.read(gd_slot, 4) != struct.pack('<I', GD_ORIGINAL):
            raise RuntimeError('GD pointer is not stock; refusing to proceed')
        if shell.read(uncached(GD_ORIGINAL), 4) != GD_HANDLER_BYTES:
            raise RuntimeError('stock GD handler bytes differ; wrong image?')

        print('\n-- save region --')
        original = shell.read(lo, region_len)
        print(f'  {original.hex()}')

        print('\n-- upload blob --')
        written = True
        shell.write_long(mailbox, SENTINEL)
        shell.write_bytes(staging, image)
        back = shell.read(staging, len(image))
        if back != image:
            raise RuntimeError(f'readback mismatch\n  wrote {image.hex()}\n  read  {back.hex()}')
        print('  readback matches byte-for-byte')

        print('\n-- hook GD and execute --')
        hooked = True
        shell.write_long(gd_slot, entry)
        if shell.read_long(gd_slot) != entry:
            raise RuntimeError('hook readback failed')
        shell.exchange('GD')
        executed = True
        got = shell.read_long(mailbox)
        if got == MAGIC:
            print(f'\nSUCCESS: mailbox holds {got:#010x}. Blob executed and returned.')
        elif got == SENTINEL:
            raise RuntimeError(f'mailbox still {got:#010x}: blob did not reach the marker write')
        else:
            raise RuntimeError(f'mailbox holds {got:#010x}, expected {MAGIC:#010x}')
        return 0
    finally:
        print('\n-- restore --')
        fail = []
        try:
            if hooked:
                shell.write_long(gd_slot, GD_ORIGINAL)
                if shell.read_long(gd_slot) != GD_ORIGINAL:
                    fail.append('GD POINTER NOT RESTORED')
                else:
                    print('  GD pointer restored and verified')
            if written and original is not None:
                shell.write_bytes(lo, original)
                if shell.read(lo, region_len) != original:
                    fail.append('STAGING BYTES NOT RESTORED')
                else:
                    print('  region restored and verified')
        except Exception as exc:
            fail.append(f'restore error: {exc}')
        finally:
            shell.close()
        if fail:
            print('\n'.join('  ' + f for f in fail))
            print('  POWER-CYCLE THE DECK before further use.')
        if executed:
            print('  Note: uploaded code ran and drew to the live screen. If the deck '
                  'behaves oddly, power-cycle it.')


if __name__ == '__main__':
    sys.exit(main())
