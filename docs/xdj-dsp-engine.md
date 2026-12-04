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

## Results on the deck (MXK - Time Out, three stems, AES67 on; per 5 s)

| | SH-4 CPU | DSP | engine ms | stems feed / pull ms | render ms |
|---|---|---|---|---|---|
| before (SH-4 renders, DSP decodes FLAC pages) | 46 % | 24 % | 1600 | ~600 / ~500 | 300 |
| stage 1 (DSP renders, SH-4 uploads track + stems) | 56 % | 24 % | 2100 | 570 / 560 | 800 |
| stage 2 (stems made on the DSP into its rings) | 31-34 % | 35-38 % | 870 | 370-450 / 0 | 305 |

Stage 1 alone cost more: the SH-4 still made the stems, then sent them
over the host port as well. Stage 2 is the win: the SH-4 now only reads
pages off the stick and writes them to the DSP (the "flac" figure is that
host-port write), uploads the track around the playhead, and sends a
command a block. The SH-4's "render" figure is the track upload and the
commands.

Checked on the deck with the drums muted: stems served 100 %, and the
three stem rings summed correlate 0.997 with the track ring at lag 0
(frames read 2 s behind the playhead; frames ahead of it may still be in
the DSP's cache, which the host port doesn't see).

How the stem ring is made (dsp/stems/main.c, DSPX_DIRECT): a page's
frames at the mid rate (48 kHz after halving) stay in a per-role buffer;
then Catmull-Rom to the track's rate as Conv::pull, stepped by an integer
phase (k + rem / track_rate, rem += mid_rate a frame) instead of a double
product, into DSPX_RING_AT(1 + role); the job's t_next tells the SH-4 how
far, which becomes StemStream's window. The full-mix role (alignment)
still reads back as before.

## Stage 3: the track decoded on the DSP

The SH-4 keeps the MP3's frame index, seeks and the file reads, and sends
whole frames (up to 48, with a frame's worth of bytes past the last: the
decoder looks past a frame) as a job to dsp/stems/track.c, which decodes
them with the same decoder (backspin-dj/mpeg-decoders) into a 32 MB track
ring at 0xC2000000 (2^23 frames: engine.cpp's 3-minute window) and hands
back a peak a 128 frames for the waveform. A WAV goes the same way as
16-bit PCM jobs. The job says how many frames to drop (a seek's pre-roll)
and keep, so the SH-4 knows the window without the samples. The DSP writes
the frames back to SDRAM after each job, so the SH-4 can read some back
(stem alignment: TrackStream::get through TrackOffload::read).

Emulator: test_audio bit-exact (the WAV through PCM jobs); the stems align
to the DSP's MP3 decode at the same +1137 frames, correlation 0.9999, as
to the SH-4's. Deck, playing with three stems and AES67: SH-4 30-32 %, DSP
37-41 %, 30 fps; a needle seek plays on with stems served 100 %.

A trap met on the way: with commandBlock() inlined into engine::service(),
GCC's SH-4 FPU mode switching left FPSCR.PR set before an fldi1 (illegal
in double mode): a reset on PLAY. It is kept out of line.
