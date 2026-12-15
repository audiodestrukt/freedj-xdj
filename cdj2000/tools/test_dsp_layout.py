#!/usr/bin/env python3
"""The C6747's SDRAM map (dsp/stems/shared.h) against each XDJ's real SDRAM,
with no emulator: the emulator gives every C6747 64 MB, so it never saw the
XDJ-700's bug (issue #6).

The XDJ-700's C6747 has 32 MB: stock 1.15's loader sets EMIFB SDCR
0x00814621 and clears exactly 32 MB from 0xC0000000, and an address from
0xC2000000 is 0xC0000000 again. The track ring at 0xC2000000 (sized for the
XDJ-1000MK2's 64 MB) wrote over the DSP program 6 s into a track.

For each board, as its DSP program is built (the XDJ-700 with
-DDSPX_SDRAM_32MB): every region the program or the main board uses (the
program from its ELF, its stack, the shared page, the render commands, the
decode job's input and peaks, the track ring, the stems' rings) lies inside
that board's SDRAM, and no two overlap. Then each board's image carries its
own DSP program, and the XDJ-1000MK2's map is the one it has always had.

  python3 tools/test_dsp_layout.py               (after make for both XDJs)
  SHARED_H=old/shared.h python3 tools/test_dsp_layout.py   (another map: the
      layout checks only, which fail on the map before the fix)
"""
import json, os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SHARED_H = os.environ.get("SHARED_H", os.path.join(ROOT, "dsp/stems/shared.h"))
OTHER_MAP = "SHARED_H" in os.environ
SDRAM = 0xC0000000
STACK_TOP = 0xC0800000          # dsp/stems/start.s: b15 = 0xC07FFFF8
STACK_ROOM = 0x10000            # at least this much between the program's end and the stack top
MIB = 1 << 20

# board: (SDRAM bytes, the DSP program it is built with, its -D flags, its image)
BOARDS = {
    "xdj1000mk2": (64 * MIB, "build/dsp_stems", [], "build-xdj1000mk2/main.bin"),
    "xdj700":     (32 * MIB, "build/dsp_stems_xdj700", ["-DDSPX_SDRAM_32MB"], "build-xdj700/main.bin"),
}

fails = 0


def check(ok, what):
    global fails
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        fails += 1


# The map's numbers, as the DSP's compiler sees them: a host program prints
# them. The asserts in shared.h are left out, so a broken map still prints
# (and fails here, by name) rather than failing to compile.
PROBE = r"""
#include <stdio.h>
#define _Static_assert(c, m)
#define static_assert(c, m)
#include SHARED
int main(void)
{
    printf("{\"entry\": %u, \"shared\": %u, \"in0\": %u, \"in_bytes\": %u, \"out0\": %u, \"out_frames\": %u, \"roles\": %u,"
           " \"cmds\": %u, \"ncmd\": %u, \"tin\": %u, \"tin_bytes\": %u, \"tpeaks\": %u, \"tmaxfr\": %u, \"tflac_block\": %u,"
           " \"track\": %u, \"tframes\": %u, \"twindow\": %u, \"rings\": %u, \"rframes\": %u, \"ring1\": %u, \"ring_step\": %u",
           DSPX_ENTRY, DSPX_SHARED, DSPX_IN(0), DSPX_IN_BYTES, DSPX_OUT(0), DSPX_OUT_FRAMES, DSPX_ROLES,
           DSPX_CMDS, DSPX_NCMD, DSPX_TIN, DSPX_TIN_BYTES, DSPX_TPEAKS, DSPX_TMAXFR, DSPX_TFLAC_BLOCK,
           DSPX_TRACK, DSPX_TFRAMES, (unsigned)(DSPX_TFRAMES * 4u), DSPX_RINGS, DSPX_RFRAMES, DSPX_RING_AT(1), DSPX_RING_AT(2) - DSPX_RING_AT(1));
#ifdef DSPX_SDRAM_END
    printf(", \"sdram_end\": %u", DSPX_SDRAM_END);
#endif
#ifdef DSPX_TWINDOW
    printf(", \"twindow_macro\": %u", DSPX_TWINDOW);
#endif
    printf("}\n");
    return 0;
}
"""


def dsp_map(flags):
    with tempfile.TemporaryDirectory() as d:
        src, exe = os.path.join(d, "probe.c"), os.path.join(d, "probe")
        open(src, "w").write(PROBE)
        subprocess.run(["gcc", "-std=c11", f'-DSHARED="{SHARED_H}"', *flags, src, "-o", exe], check=True)
        return json.loads(subprocess.run([exe], check=True, capture_output=True, text=True).stdout)


def elf_extent(path):
    """[lowest, highest) address of the ELF's allocated sections (code, data, bss)."""
    b = open(path, "rb").read()
    assert b[:4] == b"\x7fELF" and b[4] == 1, f"{path}: not a 32-bit ELF"
    e = "<" if b[5] == 1 else ">"
    shoff, = struct.unpack_from(e + "I", b, 0x20)
    shentsize, shnum = struct.unpack_from(e + "HH", b, 0x2E)
    lo, hi = 1 << 32, 0
    for i in range(shnum):
        _, _, flags, addr, _, size = struct.unpack_from(e + "IIIIII", b, shoff + i * shentsize)
        if flags & 2 and size:                       # SHF_ALLOC
            lo, hi = min(lo, addr), max(hi, addr + size)
    return lo, hi


def regions(m, prog):
    r = []
    if prog:
        r.append(("the DSP program (code, data, bss)", prog[0], prog[1]))
        r.append(("its stack (at least 64 KB)", STACK_TOP - STACK_ROOM, STACK_TOP))
    r.append(("the shared page's headers and jobs", m["shared"], m["in0"]))
    r.append(("the stems' input buffers", m["in0"], m["in0"] + m["roles"] * m["in_bytes"]))
    r.append(("the stems' output buffers", m["out0"], m["out0"] + m["roles"] * m["out_frames"] * 4))
    r.append(("the render commands", m["cmds"], m["cmds"] + m["ncmd"] * 128))
    r.append(("the decode job's input", m["tin"], m["tin"] + m["tin_bytes"]))
    # a peak a 128 frames, for the most a job decodes: DSPX_TMAXFR FLAC frames of the largest block
    r.append(("the decode job's peaks", m["tpeaks"], m["tpeaks"] + m["tmaxfr"] * m["tflac_block"] // 128 + 2))
    r.append(("the track ring", m["track"], m["track"] + m["tframes"] * 4))
    for k in range(1, m["rings"]):
        at = m["ring1"] + (k - 1) * m["ring_step"]
        r.append((f"stem ring {k}", at, at + m["rframes"] * 4))
    return r


for board, (size, prog_base, flags, image) in BOARDS.items():
    print(f"--- {board}: {size // MIB} MB of SDRAM")
    m = dsp_map(flags)
    end = SDRAM + size
    prog = None
    if not OTHER_MAP:
        prog = elf_extent(os.path.join(ROOT, prog_base + ".elf"))
        check(prog[0] == m["entry"], f"the program is linked at DSPX_ENTRY ({prog[0]:#x})")
        print(f"     the program ends at {prog[1]:#x}")
    if "sdram_end" in m:
        check(m["sdram_end"] == end, f"shared.h's DSPX_SDRAM_END is {size // MIB} MB ({m['sdram_end']:#x})")
    if "twindow_macro" in m:
        check(m["twindow_macro"] == m["tframes"] * 4, "engine.cpp's window (DSPX_TWINDOW) is the track ring's size")
    r = regions(m, prog)
    for name, lo, hi in r:
        check(SDRAM + MIB <= lo < hi <= end,
              f"{name} [{lo:#x}, {hi:#x}) inside {SDRAM + MIB:#x}..{end:#x}")
    for i, (a, alo, ahi) in enumerate(r):
        for b_, blo, bhi in r[i + 1:]:
            if alo < bhi and blo < ahi:
                check(False, f"{a} [{alo:#x}, {ahi:#x}) overlaps {b_} [{blo:#x}, {bhi:#x})")
    check(all(not (alo < bhi and blo < ahi) for i, (_, alo, ahi) in enumerate(r) for _, blo, bhi in r[i + 1:]),
          f"no two of the {len(r)} regions overlap")

if not OTHER_MAP:
    # The XDJ-1000MK2 keeps the map it has always had: 64 MB, the track ring
    # of 32 MB at 0xC2000000 (190 s), and the program it was built with.
    mk2 = dsp_map([])
    check((mk2["track"], mk2["tframes"]) == (0xC2000000, 1 << 23),
          "XDJ-1000MK2: the track ring is still 32 MB at 0xC2000000")
    x700 = dsp_map(["-DDSPX_SDRAM_32MB"])
    check((x700["track"], x700["tframes"]) == (0xC0C00000, 1 << 21), "XDJ-700: the track ring is 8 MB at 0xC0C00000")
    # Everything else in the map is the same for both.
    same = {k: v for k, v in mk2.items() if k not in ("track", "tframes", "twindow", "twindow_macro", "sdram_end")}
    check(all(x700[k] == v for k, v in same.items()), "the rest of the map is the same on both decks")

    # Each image carries its own deck's DSP program, and not the other's.
    progs = {b: open(os.path.join(ROOT, p + ".bin"), "rb").read() for b, (_, p, _, _) in BOARDS.items()}
    check(progs["xdj700"] != progs["xdj1000mk2"], "the two DSP programs differ")
    for board, (_, _, _, image) in BOARDS.items():
        img = open(os.path.join(ROOT, image), "rb").read()
        other = "xdj1000mk2" if board == "xdj700" else "xdj700"
        check(progs[board] in img and progs[other] not in img,
              f"{board}'s image carries its own DSP program ({len(progs[board])} bytes), not the {other}'s")

print("\nall passed" if not fails else f"\n{fails} failed")
sys.exit(1 if fails else 0)
