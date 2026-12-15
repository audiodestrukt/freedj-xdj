// The CDJ-2000's DSP (a TI C6727) from the main board: boot our program
// (dsp/audio.s) through the host port, and feed it PCM.  See docs/audio.md.
#pragma once
#include <stdint.h>

namespace dsp {
bool boot();                                    // true once the program says it runs
int  room();                                    // stereo frames the ring can take now
int  queued();                                  // stereo frames in the ring, not yet played
void push(const int16_t *lr, int frames);       // interleaved 16-bit stereo
void flush();                                   // drop what is queued (a cue)
uint32_t halves();
const char *port_speed();
}
struct StemOffload;
struct TrackOffload;
namespace dsp {
StemOffload *stem_offload();
TrackOffload *track_offload();                  // the DSP decoding the track (XDJ, with the render engine), or null                    // the DSP decoding the stems' pages (XDJ), or null
int load_pct();                                 // the DSP's load since the last call (%), or -1                       // ", host port w .. r .. KB/s" once measured (XDJ), else ""                              // 16-frame halves the DAC has been sent
// The audio engine on the DSP (XDJ; docs/xdj-dsp-engine.md): a render
// command per block instead of PCM, and the track and stems in rings there.
bool render_engine();                           // our DSP program renders: use render(), not push()
bool lost();                                    // once, after our program stopped mid-play: reopen the track (its decode was there)
int  render_room();                             // frames of commands it can take now (the PCM ring's room, less those waiting)
void render(void *cmd);                         // a struct dspx_cmd (its seq set here)
void ring_write(int k, int32_t first, const int16_t *lr, int n);   // frames into ring k (0 the track, 1-3 stems)
void ring_publish(int k, int32_t lo, int32_t hi);                   // ring k holds [lo, hi): after the frames
void track_frames(uint32_t n);                  // the track's length, for the renderer
struct RenderState { double kl_pos; int kl_held; uint32_t hits, misses, cycles; };
bool render_state(RenderState &s);              // the DSP's side, as of its last command
int  pcm_read(int16_t *lr, int max);            // frames rendered since the last call (for AES67)
} // namespace dsp
