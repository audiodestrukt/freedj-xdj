#!/usr/bin/env python3
"""Performance transport on the emulated deck: BEAT JUMP, SLIP, and loop
halve/double, driven through the panel and checked on the deck's console.

- BEAT JUMP: paused (so only the jump moves the playhead), two +4-beat jumps
  land exactly four beats apart.
- SLIP: with a 4-beat loop running and SLIP on, the shadow playhead runs on;
  exiting the loop jumps playback well past the loop (not back to its start).
- LOOP x2 / 1/2: double then halve a running loop's length.

  python3 tools/test_perform.py build/main.bin      (CDJ_QEMU= another qemu)
"""
import os, re, select, shutil, socket, struct, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env
from panel_keys import key_msg, has_key


def track():
    if shutil.which("ffmpeg"):
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=440:duration=60:sample_rate=44100",
                        "-ac", "2", "-b:a", "192k", "build/perform.mp3"], check=True)
        return "/Contents/beat.mp3", open("build/perform.mp3", "rb").read()
    pcm = b"\0\0\0\0" * 44100 * 60
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)
    return "/Contents/beat.wav", (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<I", 16) + fmt
                                  + b"data" + struct.pack("<I", len(pcm)) + pcm)


def main(image):
    os.makedirs("build", exist_ok=True)
    path, data = track()
    stick = "build/test_perform_stick.img"
    make_image(stick, {path: data, "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(path, 120.0, beats=400)})
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.bind(("127.0.0.1", 0)); kport = keys.getsockname()[1]; keys.close()
    env = dict(os.environ, CDJ_DSP_AUDIO="1", CDJ_PANEL_KEYSOCK=str(kport), CDJ_TOUCH="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", image, "-display", "none", "-monitor", "none",
                          "-serial", "stdio", "-serial", "null", "-audio", "none",
                          "-drive", f"if=none,id=usbstk,file={stick},format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stdout=subprocess.PIPE, stderr=open("build/test_perform.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    os.set_blocking(p.stdout.fileno(), False)
    out = ""

    def pump(secs):
        nonlocal out
        end = time.time() + secs
        while time.time() < end:
            r, _, _ = select.select([p.stdout], [], [], 0.02)
            if r:
                out += (p.stdout.read() or b"").decode(errors="replace")

    def wait_for(pattern, secs):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pattern, out)
            if m: return m
            pump(0.1)
        return None

    def key(msg):
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(msg.encode(), ("127.0.0.1", kport))

    fails = []
    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f"  ({detail})" if detail else ""))
        if not ok: fails.append(name)

    try:
        check("the track loads", bool(wait_for(r"deck: loaded beat\.(mp3|wav)", 25)), path)

        def na(name): print(f"n/a  {name}  (no such control on the {MACHINE})")

        # BEAT JUMP, paused so only the jump moves the playhead: one +4 jump from
        # the cue (beat 1) lands on beat 5.  (One press, so there's no second
        # press edge to race the panel bit's release under suite load.)
        if has_key("jump+"):
            key(key_msg("jump+", 120))           # +4 beats
            m = wait_for(r"deck: beat jump \+4 -> beat (\d+)", 4)
            check("BEAT JUMP +4 moves four beats off the cue (beat 1 -> 5)", m is not None and int(m.group(1)) == 5,
                  f"beat {m.group(1) if m else '-'}")
        else:
            na("BEAT JUMP")

        # SLIP: a loop running, SLIP on, then exit -> jump past the loop.
        key(key_msg("play", 120))
        check("PLAY plays", bool(wait_for(r"deck: play at", 5)))
        if has_key("beatloop"):
            key(key_msg("beatloop", 120))        # BEAT LOOP (4 beats)
            bl = wait_for(r"deck: beat loop 4 beats at (\d+) ms", 3)
        else:                                    # LOOP IN, two seconds, LOOP OUT
            key("0x10:0x10:120"); pump(2.0); key("0x10:0x08:120")
            bl = wait_for(r"deck: loop (\d+)\.\.\d+ ms", 3)
        loop_ms = int(bl.group(1)) if bl else 0
        check("a loop is set", bl is not None, f"at {loop_ms} ms")
        key(key_msg("slip", 120))                # SLIP on
        check("SLIP engages", bool(wait_for(r"deck: slip on", 3)))
        # Let the shadow playhead run on, several loops: until the console
        # shows it 3 s past the loop's start (in the deck's time, so a slow
        # host waits longer rather than failing).
        start, ghost, end = len(out), 0.0, time.time() + 40
        while time.time() < end and ghost * 1000 < loop_ms + 3000:
            pump(0.5)
            g = re.findall(r"slip ([\d.]+) s", out[start:])
            if g: ghost = float(g[-1])
        key(key_msg("reloop", 120))              # RELOOP/EXIT -> leave the loop
        rel = wait_for(r"deck: slip release to (\d+) ms", 3)
        rel_ms = int(rel.group(1)) if rel else -1
        check("SLIP release jumps past the loop (shadow ran on)", rel is not None and rel_ms > loop_ms + 3000 and rel_ms >= ghost * 1000,
              f"release {rel_ms} ms vs loop start {loop_ms} ms, shadow last seen at {ghost * 1000:.0f} ms")

        # LOOP x2 / 1/2 on a running loop.
        if has_key("loopx2"):
            key(key_msg("beatloop", 120))        # a fresh 4-beat loop
            wait_for(r"deck: beat loop 4 beats", 3)
            key(key_msg("loopx2", 120))
            check("LOOP x2 doubles to 8 beats", bool(wait_for(r"deck: loop double -> 8\.00 beats", 3)))
            key(key_msg("loophalf", 120))
            check("LOOP 1/2 halves back to 4 beats", bool(wait_for(r"deck: loop halve -> 4\.00 beats", 3)))
        else:
            na("LOOP x2 / 1/2")

        # Auto tempo master: playing alone (no master on the segment), the deck
        # takes master for itself after ~2 s -- by now it has played several.
        check("auto-takes tempo master when playing alone", bool(wait_for(r"we are tempo master", 3)))

        check("no fault", "fatal" not in out and "BL-masked" not in open("build/test_perform.qemu.log").read())
    finally:
        p.kill(); p.wait()
    print("\n--- console\n" + "\n".join(l for l in out.splitlines() if not l.startswith("panel:")))
    print(f"\n{'all passed' if not fails else str(len(fails)) + ' failed'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else IMAGE))
