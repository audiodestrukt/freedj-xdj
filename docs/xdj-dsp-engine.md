# XDJ: the audio engine on the DSP

Goal: the SH-4 stops touching audio samples. Today it renders every block
(varispeed or WSOLA key lock), mixes the stems into it, and pushes the PCM
to the DSP; for stems it also reads every decoded stem frame back over the
host port and converts it into its own stem ring (~22 % of the SH-4 with
three stems). Factory parity and Tom's figure (3 stems + key lock at 14 %
of the DSP) say the DSP should do all of it.

## Split

The SH-4 keeps what is cheap and stateful: the playhead (d.pos, loops,
cues, slip, sync, scratch targets), the MP3 decode (into its whole-track
buffer, as now: a burst after a load, ~0 once ahead), the stems' page
scheduling and the stick. The DSP does everything per sample.

Per 256-frame output block the SH-4 sends a **render command** instead of
PCM: mode (silence / varispeed / scratch / key lock), the block's start
position and step, loop bounds, the stem gains at the block's start and
end (the ramps), key lock's speed. The SH-4 still runs the same position
arithmetic for each block (no samples): it stays the authority on where the
deck is; the DSP takes each block's start from the command. Key lock is
the exception: WSOLA holds input, so the DSP keeps its own input cursor and
the SH-4 resyncs it (a flag) on a seek, a jump or a mode change.

## DSP memory (64 MB SDRAM; stock's buffers are dead after the takeover)

- 0xC1000000 track ring: 2^20 stereo frames (4 MB, 23.8 s at 44.1 kHz),
  slot = frame & (2^20 - 1). The SH-4 uploads decoded PCM around the
  playhead (8 s ahead, what it has behind) and publishes the range held.
- 0xC1400000 + r * 4 MB: the three stems' rings, indexed the same way.
  Stage 1: uploaded by the SH-4 from its stem ring. Stage 2: made on the
  DSP from its own decode (no read-back, no SH-4 conversion).
- 0xC0A00000 render commands, 64 x 128 bytes.
- The PCM ring in L2 (DSPX_RING) is now written by the DSP's renderer.

## Stages

1. Render (varispeed, scratch, key lock) and the stem mix on the DSP, from
   rings the SH-4 uploads. AES67 reads the rendered PCM back (only when on).
2. Stems made on the DSP into their rings: the read-back and the SH-4's
   conversion go away.
3. Later, if it matters: the MP3 decode (a window, not the whole track).
