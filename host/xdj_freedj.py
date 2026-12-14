#!/usr/bin/env python3
"""Talk to FreeDJ running on the XDJ-1000MK2 (after host/xdj_takeover.py),
through its USB shell (cdj2000/main/hidshell.cpp) on the HID interface stock
enumerated.

  python3 host/xdj_freedj.py console            # FreeDJ's console log, live
  python3 host/xdj_freedj.py rl 0xFFE20008      # 32-bit read (rw: 16-bit)
  python3 host/xdj_freedj.py lw ADDR VALUE      # 32-bit write (ww: 16-bit)
  python3 host/xdj_freedj.py reload             # build, upload, restart into it
  python3 host/xdj_freedj.py press Sync         # a button pressed and released
  python3 host/xdj_freedj.py aes67 192.168.68.64 # the deck's audio as RTP L24 to there, on 5002 + 2 x its player number (a port after the address: that one; off: stop); reload sends it there again
  python3 host/xdj_freedj.py ev Browse 3        # a relative control: +3 detents
  python3 host/xdj_freedj.py ev TempoFader 0.5  # an absolute control (0..1)
  python3 host/xdj_freedj.py touch X Y          # a tap on the screen
"""
import os, re, select, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xdj_bigscreen as b
from xdj_shell import Shell
from xdj_takeover import IMG, STAGE, TAKEOVER, ARGS, ROOT


def event_types():
    """deck::Type's names to values, from src/deck_event.h."""
    h = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'deck_event.h')).read()
    body = h[h.index('enum class Type'):]
    body = body[body.index('{') + 1:body.index('};')]
    names = re.findall(r'^\s*([A-Za-z]\w*)\s*,', re.sub(r'//.*', '', body), re.M)
    return {n: i for i, n in enumerate(names)}


class FreeDJ(Shell):
    def __init__(self, **kw):
        super().__init__(verbose=False, **kw)
        while select.select([self.fd], [], [], 0.3)[0]:   # replies left over from an earlier session
            os.read(self.fd, 64)
        v = self.exchange('?V').strip()
        if v != b'FREEDJ':
            raise RuntimeError(f'not FreeDJ (?V -> {v!r}); stock answers 1.45: use xdj_takeover.py')

    def cmd(self, c):
        return self.exchange(c).decode('ascii', 'replace').strip()

    def rl(self, a): return int(self.cmd(f'{a:x}RL'), 16)
    def rw(self, a): return int(self.cmd(f'{a:x}RW'), 16)
    def lw(self, a, v): self.cmd(f'{a:x},{v:x}LW')
    def ww(self, a, v): self.cmd(f'{a:x},{v:x}WW')

    def event(self, name, pressed=False, delta=0, position=0.0):
        """Hand engine::apply a deck event, as a control would."""
        t = event_types()[name]
        flags = int(pressed) | int(round(position * 1000)) << 8
        return self.cmd(f'{t:x},{flags:x},{delta & 0xFFFF:x}EV')

    def press(self, name, **kw):
        self.event(name, pressed=True, **kw)
        self.event(name, pressed=False, **kw)

    def console(self):
        """Everything FreeDJ has printed since the last call."""
        out = ''
        while True:
            chunk = self.cmd('?C').replace('|', '\n')
            if not chunk:
                return out
            out += chunk

    def fast_load(self, addr, data):
        data = b.padded(data)
        if self.cmd(f'{addr:x},{len(data):x}FL') != 'FL go':
            raise RuntimeError('FL not accepted')
        t0 = time.monotonic()
        for o in range(0, len(data), 64):
            rep = b'\0' + data[o:o + 64].ljust(64, b'\0')
            if os.write(self.fd, rep) != len(rep):
                raise OSError('short HID write')
        old, self.timeout = self.timeout, 10
        try:
            r = self.cmd('')                      # the FL reply arrives when the load ends
        finally:
            self.timeout = old
        want = b.host_sum(data)
        if r != f'FL {want:08x}':
            raise RuntimeError(f'fast load failed: {r!r}, want FL {want:08x}')
        return time.monotonic() - t0

    def exchange(self, command):
        if command == '':                          # just wait for a reply
            end = time.monotonic() + self.timeout
            out = b''
            while time.monotonic() < end:
                if select.select([self.fd], [], [], max(0, end - time.monotonic()))[0]:
                    out += os.read(self.fd, 64).rstrip(b'\0')
                    if out.endswith(b'\r\n'):
                        break
            return out
        return super().exchange(command)


# The last `aes67` target, so a reload (which restarts FreeDJ, AES67 off)
# can send the audio there again.
AES67_LAST = os.path.join(os.environ.get('XDG_CACHE_HOME', os.path.expanduser('~/.cache')), 'freedj-xdj-aes67')


def aes67_cmd(f, a):
    """aes67 <ip> [port] | aes67 off: start or stop the RTP audio, and remember it."""
    if a[0] == 'off':
        r = f.cmd('0AE')
        if os.path.exists(AES67_LAST): os.remove(AES67_LAST)
        return r
    ip = int.from_bytes(bytes(int(o) for o in a[0].split('.')), 'big')
    r = f.cmd(f'{ip:x},{int(a[1]):x}AE' if len(a) > 1 else f'{ip:x}AE')
    os.makedirs(os.path.dirname(AES67_LAST), exist_ok=True)
    open(AES67_LAST, 'w').write(' '.join(a))
    return r


def restore_aes67(timeout=90):
    """After a reload: wait for FreeDJ to answer, then send its audio where it went before."""
    if not os.path.exists(AES67_LAST):
        return
    a = open(AES67_LAST).read().split()
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        time.sleep(3)
        try:
            with FreeDJ() as f:
                time.sleep(5)                       # the network up (DHCP) before the stream starts
                aes67_cmd(f, a)
                print(f'AES67 audio to {" ".join(a)} again')
                return
        except Exception:
            continue
    print(f'AES67 not restored (FreeDJ did not answer): xdj_freedj.py aes67 {" ".join(a)}')


def reload(build=True, sq=1):
    if build:
        subprocess.run(['make', '-s', '-C', os.path.join(ROOT, 'cdj2000'), 'BOARD=xdj1000mk2', f'SQ={sq}'], check=True)
    else:
        # The image on disk is whatever was built last: the emulator tests
        # build SQ=0, whose blitter rolls the deck's screen. Refuse it.
        stamp = os.path.join(ROOT, 'cdj2000', 'build-xdj1000mk2', 'sq.stamp')
        built = open(stamp).read().strip() if os.path.exists(stamp) else '?'
        if built != str(sq):
            raise SystemExit(f'the image was built with SQ={built}, the deck needs SQ={sq}: reload without --no-build')
    b.make('takeover.bin')
    img = open(IMG, 'rb').read()
    take = open(os.path.join(b.PAYLOADS, 'takeover.bin'), 'rb').read()
    with FreeDJ() as f:
        print(f'image {len(img)} bytes: {f.fast_load(STAGE | 0xA0000000, img):.1f}s')
        f.fast_load(TAKEOVER | 0xA0000000, take)
        f.lw(ARGS | 0xA0000000, STAGE | 0xA0000000)
        f.lw((ARGS + 4) | 0xA0000000, len(b.padded(img)))
        os.write(f.fd, b'\0' + f'{TAKEOVER | 0xA0000000:x}GO\r'.encode().ljust(64, b'\0'))
    print('restarting into the new image')
    restore_aes67()


def main():
    a = sys.argv[1:]
    if not a or a[0] == 'console':
        with FreeDJ() as f:
            while True:
                sys.stdout.write(f.console()); sys.stdout.flush()
                if a[1:2] == ['--once']:
                    return 0
                time.sleep(0.2)
    if a[0] == 'reload':
        reload(build='--no-build' not in a)
        return 0
    with FreeDJ() as f:
        n = lambda x: int(x, 0)
        if a[0] == 'rl': print(f'{f.rl(n(a[1])):#010x}')
        elif a[0] == 'rw': print(f'{f.rw(n(a[1])):#06x}')
        elif a[0] == 'lw': f.lw(n(a[1]), n(a[2]))
        elif a[0] == 'ww': f.ww(n(a[1]), n(a[2]))
        elif a[0] == 'press': f.press(a[1])
        elif a[0] == 'ev':
            v = a[2] if len(a) > 2 else '0'
            if '.' in v: f.event(a[1], position=float(v))
            else: f.event(a[1], pressed=True, delta=int(v, 0))
        elif a[0] == 'touch':                       # delta = x, position = y (px)
            x, y = int(a[1]), int(a[2])
            f.event('Touch', pressed=True, delta=x, position=y)
            time.sleep(0.08)
            f.event('Touch', pressed=False, delta=x, position=y)
        elif a[0] == 'aes67':                       # aes67 <ip> [port] | aes67 off (remembered for reload)
            print(aes67_cmd(f, a[1:]))
        else: print(__doc__); return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())
