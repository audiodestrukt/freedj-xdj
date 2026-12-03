#!/usr/bin/env python3
"""Rehearse the deck takeover in the XDJ emulator: FreeDJ's image staged at
0x14800000 and payloads/takeover.bin at 0x14900000 (as the fast loader leaves
them on the deck), entered from a stub standing in for stock's GD redirect.
Passes if FreeDJ boots after the copy and its screen comes up.

  python3 host/test_takeover_emu.py
"""
import os, socket, subprocess, sys, tempfile, time
HERE = os.path.dirname(os.path.abspath(__file__))
PAY = os.path.join(HERE, 'payloads')
IMG = os.path.join(HERE, '..', 'cdj2000', 'build-xdj1000mk2', 'main.bin')
QEMU = os.environ.get('CDJ_QEMU', os.path.expanduser('~/sandbox/cdj-nxs2-build/qemu-build/qemu-system-sh4'))


def main():
    n = os.path.getsize(IMG); n += -n % 4
    subprocess.run(['make', '-s', '-C', PAY, 'takeover.bin'], check=True)
    D = ['docker', 'run', '--rm', '-u', f'{os.getuid()}:{os.getgid()}', '-v', f'{PAY}:/w', '-w', '/w', 'freedj-sh4-gcc']
    subprocess.run(D + ['sh4-linux-gnu-gcc', '-m4a', '-ml', '-nostdlib', f'-DIMG_LEN={n}', '-Wl,-Ttext=0xA8000000',
                        '-Wl,-e,_stub', '-Wl,-N', '-Wl,--build-id=none', '-x', 'assembler-with-cpp', 'takeover_stub.S', '-o', 'takeover_stub.elf'], check=True)
    subprocess.run(D + ['sh4-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', 'takeover_stub.elf', 'takeover_stub.bin'], check=True)
    tmp = tempfile.mkdtemp(prefix='takeover-emu-')
    mon = os.path.join(tmp, 'mon.sock')
    p = subprocess.Popen([QEMU, '-M', 'xdj1000mk2', '-kernel', os.path.join(PAY, 'takeover_stub.bin'),
                          '-device', f'loader,file={IMG},addr=0x14800000,force-raw=on',
                          '-device', f'loader,file={os.path.join(PAY, "takeover.bin")},addr=0x14900000,force-raw=on',
                          '-display', 'none', '-monitor', f'unix:{mon},server,nowait',
                          '-serial', f'file:{tmp}/scif0.log', '-serial', 'null', '-audio', 'none'],
                         stdout=subprocess.DEVNULL, stderr=open(os.path.join(tmp, 'qemu.log'), 'w'),
                         env=dict(os.environ, CDJ_PANEL_KEYSOCK=''))
    try:
        time.sleep(12)
        s = socket.socket(socket.AF_UNIX); s.connect(mon)
        shot = os.path.join(tmp, 'panel.ppm')
        s.send(f'screendump {shot}\n'.encode()); time.sleep(1.5)
        data = open(shot, 'rb').read()
        px = data.split(b'\n', 3)[3]
        lit = sum(1 for i in range(0, len(px), 3 * 97) if max(px[i:i + 3]) > 0x40)
        log = open(os.path.join(tmp, 'scif0.log'), 'rb').read().decode(errors='replace')
        print(log[-600:] if log else '(no serial output)')
        ok = lit > 50
        print(('ok   ' if ok else 'FAIL ') + f'FreeDJ came up after the takeover ({lit} sampled bright pixels, {shot})')
        return 0 if ok else 1
    finally:
        p.kill(); p.wait()


if __name__ == '__main__':
    sys.exit(main())
