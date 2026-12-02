#!/usr/bin/env python3
"""MK2 1.45 uploaded-code probe: upload a tiny SH-4A payload, execute it via
the GD command-table pointer, verify a mailbox marker, then restore everything.

This is step 5 of docs/usb-bootstrap-handoff.md. It proves execution of
UPLOADED instructions, which the earlier GD -> stock-?V redirect did not.

No staging address is validated anywhere in this repository, so --staging is
required and has no default. Zero-filled RAM is NOT evidence a region is
unused (see research/loader-findings.txt). Choosing a live region can crash
the deck; nothing here writes flash, so a crash needs only a power cycle.

Everything goes through the P2 uncached alias: the upload, the readback, the
GD pointer value, and the mailbox address compiled into the payload. That
keeps both D-cache write visibility and I-cache staleness out of the picture
rather than relying on an unestablished cache-maintenance procedure.
"""
import argparse, struct, sys
import xdj_payload as payload
from xdj_shell import Shell, uncached

GD_SLOT = 0x08088be4            # written through its uncached alias
GD_ORIGINAL = 0x09249376        # stock handler: rts; nop
GD_HANDLER_BYTES = bytes.fromhex('0b000900')
VERSION_ENTRY = 0x08088b98
VERSION_ENTRY_BYTES = bytes.fromhex('563f000012822409')


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--staging', required=True, metavar='HEX',
                    help='base address for the 0x18-byte payload+mailbox region, '
                         '4-byte aligned (e.g. 0b010000). REQUIRED: no safe '
                         'region has been established; you must choose one.')
    ap.add_argument('--device', help='hidraw path (default: autodiscover)')
    ap.add_argument('--run', action='store_true',
                    help='actually upload, hook, execute and restore')
    a = ap.parse_args()

    staging = uncached(int(a.staging, 16))
    mailbox = staging + payload.MAILBOX_OFFSET
    image = payload.build(staging, mailbox)
    gd_slot = uncached(GD_SLOT)

    print(f'staging region {staging:#010x}..{staging + payload.REGION_LENGTH - 1:#010x} '
          f'({payload.REGION_LENGTH} bytes, P2 uncached)')
    print(f'mailbox        {mailbox:#010x}, expect magic {payload.MAGIC:#010x} '
          f'over sentinel {payload.SENTINEL:#010x}')
    print(f'GD pointer     {gd_slot:#010x}: {GD_ORIGINAL:#010x} -> {staging:#010x}')
    print(f'region image   {image.hex()}')
    text = payload.disassemble(image, staging)
    print(text if text else '  (capstone unavailable; encoding not independently checked)')

    if not a.run:
        print('\nDry run. Sequence that --run would perform:')
        print(f'  $CDJ / ?V (require 1.45); verify GD pointer and handler are stock')
        print(f'  BR save   {staging:#x} ({payload.REGION_LENGTH} bytes, restored in finally)')
        for off in range(0, payload.REGION_LENGTH, 4):
            print(f'  LW        {staging + off:x},{struct.unpack_from("<I", image, off)[0]:x}')
        print(f'  BR verify {staging:#x} byte-for-byte, abort if it differs')
        print(f'  LW        {gd_slot:x},{staging:x}   (hook GD, last write before execution)')
        print(f'  GD        invoke the uploaded payload')
        print(f'  BR        {mailbox:#x}, expect {payload.MAGIC:#010x}')
        print(f'  LW        {gd_slot:x},{GD_ORIGINAL:x}   (restore, verified in finally)')
        print(f'  LW        restore the original {payload.REGION_LENGTH} staging bytes, verified')
        print('\nPass --run to execute. Choose --staging deliberately.')
        return 0

    shell = Shell(a.device)
    hooked = False
    written = False
    original = None
    executed = False
    try:
        print('\n-- preflight --')
        shell.handshake(b'1.45')
        if shell.read(gd_slot, 4) != struct.pack('<I', GD_ORIGINAL):
            raise RuntimeError('GD pointer is not stock; refusing to proceed')
        if shell.read(uncached(GD_ORIGINAL), 4) != GD_HANDLER_BYTES:
            raise RuntimeError('stock GD handler bytes differ; wrong image?')
        if shell.read(uncached(VERSION_ENTRY), 8) != VERSION_ENTRY_BYTES:
            raise RuntimeError('version table entry differs; wrong image?')

        print('\n-- save staging region --')
        original = shell.read(staging, payload.REGION_LENGTH)
        print(f'  original: {original.hex()}')
        if original == b'\0' * payload.REGION_LENGTH:
            print('  (all zero -- still not evidence the region is unused)')

        print('\n-- upload payload --')
        written = True   # mark before sending: a failed write may still land
        shell.write_bytes(staging, image)
        back = shell.read(staging, payload.REGION_LENGTH)
        if back != image:
            raise RuntimeError(f'readback mismatch\n  wrote {image.hex()}\n  read  {back.hex()}\n'
                               'The region is not writable RAM, or something else owns it.')
        print('  readback matches byte-for-byte')

        print('\n-- hook GD and execute --')
        hooked = True
        shell.write_long(gd_slot, staging)
        if shell.read_long(gd_slot) != staging:
            raise RuntimeError('hook readback failed')
        shell.exchange('GD')
        executed = True
        got = shell.read_long(mailbox)
        if got == payload.MAGIC:
            print(f'\nSUCCESS: mailbox holds {got:#010x}. Uploaded instructions executed '
                  'and returned to stock firmware.')
        elif got == payload.SENTINEL:
            raise RuntimeError(f'mailbox still holds the sentinel {got:#010x}: '
                               'GD did not reach the payload, or the store did not land')
        else:
            raise RuntimeError(f'mailbox holds {got:#010x}, expected {payload.MAGIC:#010x}')
        return 0
    finally:
        print('\n-- restore --')
        failures = []
        try:
            if hooked:
                shell.write_long(gd_slot, GD_ORIGINAL)
                if shell.read_long(gd_slot) != GD_ORIGINAL:
                    failures.append('GD POINTER NOT RESTORED')
                else:
                    print('  GD pointer restored and verified')
            if written and original is not None:
                shell.write_bytes(staging, original)
                if shell.read(staging, payload.REGION_LENGTH) != original:
                    failures.append('STAGING BYTES NOT RESTORED')
                else:
                    print('  staging region restored and verified')
        except Exception as exc:
            failures.append(f'restore error: {exc}')
        finally:
            shell.close()
        if failures:
            print('\n'.join('  ' + f for f in failures))
            print('  POWER-CYCLE THE DECK before further use.')
        if executed:
            print('  Note: the deck executed uploaded code. If it behaves oddly, '
                  'power-cycle it.')


if __name__ == '__main__':
    sys.exit(main())
