// Load meters for the screen (main/screen_lcdc.cpp's corner readout), worked
// out once a second by the main loop (main/main.cpp): the SH-4's share of
// the time not spent waiting at the end of a pass, and the DSP's
// (dsp::load_pct). -1: not known.
#pragma once
namespace meter {
extern int cpu_pct, dsp_pct;
}
