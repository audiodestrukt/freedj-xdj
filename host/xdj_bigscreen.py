#!/usr/bin/env python3
"""Run FreeDJ's real deck screen (common/deck_draw.c + font, ~300 KB) on the
physical XDJ-1000MK2 panel over the USB bootstrap, and time it.

Steps, each one able to abort before anything runs:
  1. preflight: shell version 1.45, GD pointer and handler stock.
  2. find staging RAM ON THE DECK: payloads/scan.bin scans for the longest
     run of 0xAA words (dense, every word) in short chunks, so no single CPU
     hold is long. Or pass --staging HEX to use a fixed base.
  3. build payloads/screen_full.bin linked at that base (make, Docker image),
     check its entry is the base and its whole span (code + .bss) fits.
  4. blast-upload (~80 s); re-scan the .bss span is still 0xAA; on-deck
     checksum of the blob must match the host's.
  5. run it via the GD redirect: N frames of dd_draw into both live
     framebuffers, bounded by a tick budget; read back frames drawn and
     per-frame times (TMU2), then restore GD and the scratch gap.

The stock firmware is frozen while a payload holds the CPU; keep --frames /
--budget-ms modest (a multi-second hold once wedged the stock shell).
Everything is addressed through the P2 uncached alias. Nothing writes flash.

  python3 host/xdj_bigscreen.py                 # dry run: build + plan only
  python3 host/xdj_bigscreen.py --run           # on the deck
  python3 host/test_payload_emu.py              # the same payload in the emulator
"""
import argparse, os, struct, subprocess, sys, time
from xdj_shell import Shell, uncached

HERE = os.path.dirname(os.path.abspath(__file__))
PAYLOADS = os.path.join(HERE, 'payloads')

GD_SLOT = 0x08088be4
GD_ORIGINAL = 0x09249376
GD_HANDLER = bytes.fromhex('0b000900')
SENTINEL = 0xB5BBB9CE
MAGIC = 0x4A444631
FREE = 0xAAAAAAAA               # what stock leaves in unused DRAM

PARAMS = 0x08080A00             # shared arg area: checksum P[0..2], scan P[0..4], screen A[0..1]
CODE = 0x08080B00               # small helper payloads (scan, checksum) load/entry here
CKSUM_RESULT = 0x08080F80
SCREEN_MBOX = 0x08080F00        # screen_full.c MBOX
SCREEN_RES = 0x08080F40         # screen_full.c R[0..4]
GAP_LO, GAP_HI = 0x08080A00, 0x08080F84   # scratch span saved/restored around the session
TICKS_PER_MS = 10416.7          # TMU2 at Pphi/4
MARGIN = 0x10000                # keep clear of the run's edges


def host_sum(blob):
    """payloads/checksum.c's hash: s = rotl(s, 5) + (w ^ i)."""
    s = 0
    for i, (w,) in enumerate(struct.iter_unpack('<I', blob)):
        s = ((((s << 5) | (s >> 27)) & 0xFFFFFFFF) + (w ^ i)) & 0xFFFFFFFF
    return s


def padded(data):
    return data + b'\x00' * (-len(data) % 4)


CACHED = False                  # --cached: link + enter at the P1 alias, caches on for the run


def entry_of(staging):
    return (staging & 0x1FFFFFFF) | 0x80000000 if CACHED else uncached(staging)


def make(*targets, staging=None):
    cmd = ['make', '-s', '-C', PAYLOADS, *targets]
    if staging is not None:
        cmd += [f'STAGING={staging:#x}', f'CACHED={int(CACHED)}']
    subprocess.run(cmd, check=True)


def symbols(elf):
    out = subprocess.run(['docker', 'run', '--rm', '-v', f'{PAYLOADS}:/w', '-w', '/w', 'freedj-sh4-gcc',
                          'sh4-linux-gnu-nm', elf], check=True, capture_output=True, text=True).stdout
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    return syms


def build_screen(staging):
    make('screen_full.bin', staging=staging)
    syms = symbols('screen_full.elf')
    blob = padded(open(os.path.join(PAYLOADS, 'screen_full.bin'), 'rb').read())
    base = entry_of(staging)
    if syms['_start'] != base:
        raise RuntimeError(f'_start {syms["_start"]:#x} is not the staging base {base:#x}')
    return blob, syms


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


def scan(shell, scan_code, lo, hi, chunk):
    """Longest run of FREE words in [lo, hi), scanned on the deck chunk by
    chunk (one short CPU hold each); runs are joined across chunk edges."""
    shell.write_bytes(uncached(CODE), scan_code)
    best_at = best_len = 0
    run_at = run_len = 0
    for a in range(lo, hi, chunk):
        b = min(a + chunk, hi)
        shell.write_long(uncached(PARAMS + 0), uncached(a))
        shell.write_long(uncached(PARAMS + 4), uncached(b))
        shell.write_long(uncached(PARAMS + 8), FREE)
        shell.write_long(uncached(PARAMS + 12), SENTINEL)
        hook_run(shell, uncached(CODE), timeout=10)
        at = shell.read_long(uncached(PARAMS + 12)) & 0x1FFFFFFF
        n = shell.read_long(uncached(PARAMS + 16))
        if at == SENTINEL & 0x1FFFFFFF:
            raise RuntimeError('scan payload did not report')
        # A run touching this chunk's start may continue the previous one.
        if n and at == a and run_len and run_at + run_len == a:
            n_join = run_len + n
            at_join = run_at
        else:
            n_join, at_join = n, at
        if n and at + n == b:
            run_at, run_len = at_join, n_join       # still open at the chunk's end
        else:
            run_at = run_len = 0
        if n_join > best_len:
            best_at, best_len = at_join, n_join
        print(f'   {a:#010x}..{b:#010x}: longest free {n:#x} at {at:#010x}')
    return best_at, best_len


def span_free(shell, scan_code, lo, hi):
    shell.write_bytes(uncached(CODE), scan_code)
    shell.write_long(uncached(PARAMS + 0), uncached(lo))
    shell.write_long(uncached(PARAMS + 4), uncached(hi))
    shell.write_long(uncached(PARAMS + 8), FREE)
    hook_run(shell, uncached(CODE), timeout=10)
    at = shell.read_long(uncached(PARAMS + 12)) & 0x1FFFFFFF
    n = shell.read_long(uncached(PARAMS + 16))
    return at == lo and n == hi - lo


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--run', action='store_true', help='talk to the deck (default: dry run)')
    ap.add_argument('--device')
    ap.add_argument('--fast', action='store_true', help='upload with the RAM-resident fast loader (payloads/fastload.c, ~5 s instead of ~70 s)')
    ap.add_argument('--cached', action='store_true', help='run from the P1 alias with the I-cache and a write-through operand cache on (restored to off before returning)')
    ap.add_argument('--force', action='store_true', help='with --staging: skip the 0xAA free checks (stock RAM may be overwritten; checksum still gates the run; may need a power cycle)')
    ap.add_argument('--staging', help='fixed staging base (hex, physical); default: scan the deck')
    ap.add_argument('--scan-lo', default='0x0A000000')
    ap.add_argument('--scan-hi', default='0x0B000000')
    ap.add_argument('--scan-chunk', default='0x200000', help='bytes per on-deck scan (one CPU hold each)')
    ap.add_argument('--frames', type=int, default=60)
    ap.add_argument('--budget-ms', type=int, default=1500, help='cap on the screen hold')
    a = ap.parse_args()
    global CACHED
    CACHED = a.cached

    make('scan.bin', 'checksum.bin')
    scan_code = padded(open(os.path.join(PAYLOADS, 'scan.bin'), 'rb').read())
    cksum_code = padded(open(os.path.join(PAYLOADS, 'checksum.bin'), 'rb').read())
    if CODE + max(len(scan_code), len(cksum_code)) > SCREEN_MBOX:
        raise RuntimeError('helper payload overlaps the mailbox')

    # Size the span with a provisional link; the base doesn't change the size.
    blob, syms = build_screen(int(a.staging, 16) if a.staging else 0x0A900000)
    span = (syms['_end'] - syms['_start'] + 0xFFF) & ~0xFFF
    print(f'screen payload {len(blob)} bytes, span with .bss {span:#x}')
    print(f'run            {a.frames} frames, hold capped at {a.budget_ms} ms')
    if not a.run:
        print('\nDry run. Pass --run to scan, upload, verify and execute on the deck.')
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
        gap_orig = shell.read(uncached(GAP_LO), GAP_HI - GAP_LO)
        if gap_orig[:0x100] != b'\xff' * 0x100:
            raise RuntimeError('scratch gap is not 0xFF filler this boot; abort')

        if a.staging:
            staging = int(a.staging, 16)
            print(f'-- fixed staging {staging:#010x}: checking the span is free --')
            if a.force:
                print('   --force: not checking (may overwrite stock RAM)')
            elif not span_free(shell, scan_code, staging, staging + span):
                raise RuntimeError('staging span is not all 0xAA; abort')
        else:
            print('-- finding free RAM on the deck --')
            at, n = scan(shell, scan_code, int(a.scan_lo, 16), int(a.scan_hi, 16), int(a.scan_chunk, 16))
            print(f'   longest free run {n:#x} bytes at {at:#010x}')
            staging = (at + MARGIN + 0xFFFF) & ~0xFFFF
            if staging + span + MARGIN > at + n:
                raise RuntimeError(f'no free run big enough for {span:#x} + margins; abort')
            print(f'   staging at {staging:#010x}')
            blob, syms = build_screen(staging)
            print('-- re-checking the span just before upload --')
            if not span_free(shell, scan_code, staging, staging + span):
                raise RuntimeError('span changed since the scan; abort')

        print(f'-- blast-upload {len(blob)} bytes --')
        t0 = time.monotonic()
        if a.fast:
            from xdj_fastload import fast_upload        # 64 B/report loader, ~54 KB/s
            fast_upload(shell, staging, blob)
        else:
            shell.blast_write(uncached(staging), blob)
        print(f'   {len(blob) // 4} words in {time.monotonic() - t0:.1f}s')

        bss_lo = (syms['__bss_start'] & 0x1FFFFFFF) & ~3
        bss_hi = ((syms['_end'] & 0x1FFFFFFF) + 3) & ~3
        print(f'-- .bss {bss_lo:#010x}..{bss_hi:#010x} still free? --')
        if not a.force and not span_free(shell, scan_code, bss_lo, bss_hi):
            raise RuntimeError('.bss span was claimed during the upload; abort')

        print('-- on-deck checksum --')
        want = host_sum(blob)
        shell.write_bytes(uncached(CODE), cksum_code)
        shell.write_long(uncached(PARAMS + 0), uncached(staging))
        shell.write_long(uncached(PARAMS + 4), len(blob) // 4)
        shell.write_long(uncached(PARAMS + 8), uncached(CKSUM_RESULT))
        shell.write_long(uncached(CKSUM_RESULT), SENTINEL)
        hook_run(shell, uncached(CODE), timeout=20)
        got = shell.read_long(uncached(CKSUM_RESULT))
        print(f'   deck {got:#010x}  host {want:#010x}  {"MATCH" if got == want else "MISMATCH"}')
        if got != want:
            raise RuntimeError('checksum mismatch: upload corrupted; not running')

        print('-- run the screen (watch the panel) --')
        shell.write_long(uncached(PARAMS + 0), a.frames)
        shell.write_long(uncached(PARAMS + 4), int(a.budget_ms * TICKS_PER_MS))
        shell.write_long(uncached(SCREEN_MBOX), SENTINEL)
        hook_run(shell, entry_of(staging), timeout=10 + a.budget_ms / 1000)
        done = shell.read_long(uncached(SCREEN_MBOX))
        if done != MAGIC:
            raise RuntimeError(f'mailbox {done:#010x}: the screen payload did not complete')
        n, total, lo, hi, hold = (shell.read_long(uncached(SCREEN_RES + 4 * i)) for i in range(5))
        ms = lambda t: t / TICKS_PER_MS
        print(f'\nSUCCESS: {n} frames drawn on the panel.')
        if n:
            avg = ms(total) / n
            print(f'   dd_draw per frame: avg {avg:.1f} ms  min {ms(lo):.1f}  max {ms(hi):.1f}'
                  f'  -> {1000 / avg:.1f} fps')
        print(f'   CPU held {ms(hold):.0f} ms  -> {n * 1000 / ms(hold):.1f} frames/s shown')
        rc, sa1, sa2, intr, tmo, waited = (shell.read_long(uncached(SCREEN_RES + 4 * i)) for i in range(5, 11))
        print(f'   LCDC as found: LDRCNTR {rc:#x}  LDSA1R {sa1:#010x}  LDSA1R_2 {sa2:#010x}  LDINTR {intr:#x}')
        im, sm, ch, sor = (shell.read_long(uncached(SCREEN_RES + 4 * i)) for i in range(11, 15))
        print(f'   vsync hunt (50 ms): LDINTR bits moving {im:#x} ({ch >> 16} changes),'
              f' LDSR bits moving {sm:#x} ({ch & 0xFFFF} changes), LDSR seen {sor:#x}')
        print(f'   vsync: {n - tmo} flips synced to the LDSR scan-line wrap, {tmo} timed out;'
              f' avg wait {ms(waited) / max(n, 1):.1f} ms')
        if n and 'dd_prof_res' in syms:
            pr = [shell.read_long(uncached(syms['dd_prof_res'] & 0x1FFFFFFF) + 4 * i) for i in range(12)]
            names = ['', 'top bar', 'wave background fill', 'wave columns', 'grid / cue / hot cues',
                     'gap fill', 'overview', 'gap fill', 'info row']
            print('\n-- profile, per frame --')
            for i in range(1, 9):
                print(f'   {i} {names[i]:<24} {ms(pr[i]) / n:7.2f} ms  {100 * pr[i] / total:5.1f}%')
            print(f'   (of which inside text(): {ms(pr[9]) / n:.2f} ms, {pr[10] // n} calls,'
                  f' {pr[11] // n} blend() calls per frame)')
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
        print('   staging RAM left as-is (power-cycle to clear)')


if __name__ == '__main__':
    sys.exit(main())
