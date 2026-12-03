#!/usr/bin/env python3
"""Fast RAM upload to the XDJ-1000MK2 over the stock HID shell, using the
RAM-resident loader payloads/fastload.c: 64 bytes per HID report instead of
one 4-byte LW command (~16x). Nothing writes flash; GD and the scratch gap
are restored; a power cycle clears it all.

Safety: the loader masks interrupts and takes pipe 6 from stock. Before any
data is sent, the host checks that stock has stopped answering "?V" (the
loader is consuming the pipe); if stock still answers, it aborts and sends
no data, so stock's shell never sees raw bytes as commands.

  make -C host/payloads fastload.bin
  python3 host/xdj_fastload.py --test 65536          # random data, verify, time
  from xdj_fastload import fast_upload                # used by xdj_bigscreen --fast
"""
import argparse, os, select, struct, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xdj_bigscreen as b
from xdj_probe import reports
from xdj_shell import Shell, uncached

HDR_MAGIC = 0x4B4C4446
PAD_REPORTS = 150
TICKS_PER_MS = 10416.7
STATUS = {1: 'ok', 2: 'idle timeout', 3: 'bad header', 4: 'short packet'}


def _drain(fd, wait=0.0):
    """Read every pending IN report; return how many there were."""
    n, end = 0, time.monotonic() + wait
    while True:
        left = max(0.0, end - time.monotonic())
        if not select.select([fd], [], [], left)[0]:
            return n
        if not os.read(fd, 64):
            return n
        n += 1


def _send(fd, payload64):
    rep = b'\0' + payload64.ljust(64, b'\0')
    if os.write(fd, rep) != len(rep):
        raise OSError('short HID write')


def fast_upload(shell, addr, data, idle_ms=2000, verbose=True):
    """Upload data (len % 4 == 0) to physical addr. Returns seconds taken.
    Raises if the loader didn't take the pipe (no data sent then) or the
    on-deck hash doesn't match."""
    if len(data) % 4:
        raise ValueError('length must be a multiple of 4')
    code = b.padded(open(os.path.join(b.PAYLOADS, 'fastload.bin'), 'rb').read())
    gap = shell.read(uncached(b.GAP_LO), b.GAP_HI - b.GAP_LO)
    fd = shell.fd
    try:
        shell.write_bytes(uncached(b.CODE), code)
        shell.write_long(uncached(b.PARAMS + 0), uncached(addr))
        shell.write_long(uncached(b.PARAMS + 4), len(data))
        shell.write_long(uncached(b.PARAMS + 8), int(idle_ms * TICKS_PER_MS))
        shell.write_long(uncached(b.SCREEN_MBOX), b.SENTINEL)
        gd = uncached(b.GD_SLOT)
        shell.write_long(gd, uncached(b.CODE))
        if shell.read_long(gd) != uncached(b.CODE):
            raise RuntimeError('GD hook readback failed')
        _drain(fd)
        t0 = time.monotonic()
        for rep in reports('GD'):
            os.write(fd, rep)
        for _ in range(PAD_REPORTS):                 # harmless if stock reads them
            for rep in reports('?V'):
                os.write(fd, rep)
        replies = _drain(fd, 0.2)
        for rep in reports('?V'):                    # the loader must swallow this one
            os.write(fd, rep)
        if _drain(fd, 0.3):
            raise RuntimeError(f'stock still answers after GD ({replies} replies): '
                               'the loader did not take the pipe; no data sent')
        _send(fd, struct.pack('<4I', HDR_MAGIC, HDR_MAGIC, uncached(addr), len(data)))
        for o in range(0, len(data), 64):
            _send(fd, data[o:o + 64])
            if (o // 64) % 64 == 63:
                _drain(fd)
        dt = time.monotonic() - t0
        # The loader returns once it has everything; stock then answers GD.
        _drain(fd, 0.5)
        end = time.monotonic() + idle_ms / 1000 + 5
        while shell.read_long(uncached(b.SCREEN_MBOX)) != b.MAGIC:
            if time.monotonic() > end:
                raise RuntimeError('loader did not report')
            time.sleep(0.2)
        got, h, skipped, status = (shell.read_long(uncached(b.PARAMS + 4 * i)) for i in range(3, 7))
    finally:
        shell.write_long(uncached(b.GD_SLOT), b.GD_ORIGINAL)
        shell.blast_write(uncached(b.GAP_LO), gap)
        if shell.read_long(uncached(b.GD_SLOT)) != b.GD_ORIGINAL:
            print('   GD RESTORE FAILED -- power-cycle the deck')
    want = b.host_sum(data)
    if verbose:
        print(f'   fast upload: {got} of {len(data)} bytes in {dt:.2f}s ({len(data) / dt / 1024:.1f} KB/s);'
              f' status {STATUS.get(status, status)}; {skipped} pad reports skipped;'
              f' hash deck {h:#010x} host {want:#010x}')
    if status != 1 or got != len(data) or h != want:
        raise RuntimeError('fast upload failed verification')
    return dt


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--test', type=int, default=65536, metavar='BYTES', help='upload this many random bytes and verify')
    ap.add_argument('--addr', default='0x14800000', help='physical destination (test only)')
    a = ap.parse_args()
    b.make('fastload.bin')
    data = os.urandom(a.test - a.test % 4)
    with Shell(verbose=False) as s:
        print('version', s.handshake())
        fast_upload(s, int(a.addr, 16), data)
    return 0


if __name__ == '__main__':
    sys.exit(main())
