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
namespace dsp {
StemOffload *stem_offload();                    // the DSP decoding the stems' pages (XDJ), or null
int load_pct();                                 // the DSP's load since the last call (%), or -1                       // ", host port w .. r .. KB/s" once measured (XDJ), else ""                              // 16-frame halves the DAC has been sent
} // namespace dsp
