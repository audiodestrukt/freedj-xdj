#!/usr/bin/env python3
"""Warms the emulator's DSP JIT before the emulator tests: plays an MP3 on the
emulated deck long enough for cdj-nxs2-qemu to compile the DSP program's hot
code (C66X_JIT_AUTO=<dir>; the modules stay in <dir> for the runs after).
Interpreted alone, the DSP falls behind real time while it decodes, and the
tests that time the deck's beats fail. Checks nothing itself.

  BOARD=xdj700 C66X_JIT_AUTO=build-xdj700/jit python3 tools/emu_warm.py [seconds]
"""
import glob, os, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fatimage import make_image, anlz
from test_link import QEMU, MACHINE, IMAGE, dsp_idle_env


def main(secs):
    jit = os.environ.get("C66X_JIT_AUTO")
    if not jit:
        print("emu_warm: C66X_JIT_AUTO is not set: nothing to warm"); return 0
    os.makedirs("build", exist_ok=True)
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=440:duration=300:sample_rate=44100",
                    "-ac", "2", "-b:a", "192k", "build/emu_warm.mp3"], check=True)
    audio = "/Contents/beat.mp3"
    make_image("build/emu_warm_stick.img", {audio: open("build/emu_warm.mp3", "rb").read(),
                                            "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT": anlz(audio, 120.0, beats=500)})
    k = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); k.bind(("127.0.0.1", 0)); kport = k.getsockname()[1]; k.close()
    env = dict(os.environ, CDJ_DSP_AUDIO="1", CDJ_PANEL_KEYSOCK=str(kport), CDJ_REPORT="1", **dsp_idle_env())
    p = subprocess.Popen([QEMU, "-M", MACHINE, "-kernel", IMAGE, "-display", "none", "-monitor", "none",
                          "-serial", "null", "-serial", "null", "-audio", "none",
                          "-drive", "if=none,id=usbstk,file=build/emu_warm_stick.img,format=raw,snapshot=on",
                          "-device", "usb-storage,drive=usbstk,port=1"],
                         stderr=open("build/emu_warm.qemu.log", "w"), stdin=subprocess.DEVNULL, env=env)
    try:
        time.sleep(20)                                # boot, and the track loads itself
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(b"0x10:0x01:200", ("127.0.0.1", kport))   # PLAY
        time.sleep(secs)
    finally:
        p.kill(); p.wait()
    mods = sorted(glob.glob(os.path.join(jit, "batch*", "m.so")))
    print(f"emu_warm: {len(mods)} compiled modules in {jit} after {secs} s")
    for l in [l for l in open("build/emu_warm.qemu.log") if "c6747: at most" in l][-3:]:
        print("  " + l.strip())
    return 0


if __name__ == "__main__":
    sys.exit(main(int(sys.argv[1]) if len(sys.argv) > 1 else 240))
