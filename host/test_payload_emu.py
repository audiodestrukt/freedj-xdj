#!/usr/bin/env python3
"""Run the on-deck screen payload (payloads/screen_full.c) in the XDJ
emulator before it goes near the deck: payloads/emu_stub.S stands in for the
stock firmware (LCDC on the stock framebuffers, the payload's arguments), then
calls the payload. Checks the mailbox and results, and that the panel shows
the deck screen (screendump).

  make -C host/payloads screen_emu.bin && python3 host/test_payload_emu.py

What this proves: the payload's struct setup, .bss clearing, font and
dd_draw run to completion and draw. What it can't: store-queue timing or the
real frame cost (the harness build has no SQ; QEMU's clock isn't the deck's).
"""
import os, re, socket, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
QEMU = os.environ.get("CDJ_QEMU", os.path.expanduser("~/sandbox/cdj-nxs2-build/qemu-build/qemu-system-sh4"))
IMAGE = os.path.join(HERE, "payloads", "screen_emu.bin")
MAGIC = 0x4A444631
MBOX, RES = 0x08080F00, 0x08080F40


def main():
    tmp = tempfile.mkdtemp(prefix="payload-emu-")
    mon = os.path.join(tmp, "mon.sock")
    p = subprocess.Popen([QEMU, "-M", "xdj1000mk2", "-kernel", IMAGE, "-display", "none",
                          "-monitor", f"unix:{mon},server,nowait", "-serial", "null", "-serial", "null",
                          "-audio", "none"],
                         stdout=subprocess.DEVNULL, stderr=open(os.path.join(tmp, "qemu.log"), "w"),
                         stdin=subprocess.DEVNULL, env=dict(os.environ, CDJ_PANEL_KEYSOCK=""))
    fails = []

    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok:
            fails.append(name)

    try:
        s = None
        for _ in range(100):
            try:
                s = socket.socket(socket.AF_UNIX); s.connect(mon); break
            except OSError:
                time.sleep(0.1)
        s.settimeout(2)

        def cmd(c):
            s.send((c + "\n").encode())
            time.sleep(0.3)
            out = b""
            try:
                while True:
                    d = s.recv(65536)
                    if not d:
                        break
                    out += d
                    if len(d) < 65536:
                        break
            except socket.timeout:
                pass
            return out.decode(errors="replace")

        def words(addr, n):
            out = cmd(f"xp /{n}wx {addr:#x}")
            vals = []
            for m in re.finditer(r"^[0-9a-f]{8}:((?: 0x[0-9a-f]{8})+)", out, re.M):
                vals += [int(x, 16) for x in m.group(1).split()]
            return vals[:n]

        mb = None
        end = time.time() + 60
        while time.time() < end:
            w = words(MBOX, 1)
            if w and w[0] == MAGIC:
                mb = w[0]; break
            time.sleep(1)
        check("payload ran to completion (mailbox magic)", mb == MAGIC, f"{mb:#x}" if mb is not None else "no read")
        r = words(RES, 5)
        check("drew all 9 frames", len(r) == 5 and r[0] == 9, f"results {[hex(x) for x in r]}")
        if len(r) == 5 and r[0]:
            check("frame timings are sane (min <= max, total covers them)", r[2] <= r[3] and r[1] >= r[3])
        shot = os.path.join(tmp, "panel.ppm")
        cmd(f"screendump {shot}")
        time.sleep(1)
        ok = os.path.exists(shot)
        detail = shot
        if ok:
            data = open(shot, "rb").read()
            # P6 header: magic, w h, max -- then RGB triples.
            parts = data.split(b"\n", 3)
            w, h = map(int, parts[1].split())
            px = parts[3]
            lit = sum(1 for i in range(0, len(px), 3 * 97) if px[i] > 0x40 or px[i + 1] > 0x40 or px[i + 2] > 0x40)
            ok = (w, h) == (800, 480) and lit > 50
            detail = f"{w}x{h}, {lit} sampled bright pixels, {shot}"
        check("the panel shows the deck screen", ok, detail)
    finally:
        p.kill(); p.wait()
    print("\nall passed" if not fails else f"\n{len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
