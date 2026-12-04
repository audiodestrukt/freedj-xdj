/* WSOLA (dsp/stems/wsola.c, src/wsola.cpp in C): one instance. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void wsola_init(void);
void wsola_reset(void);
void wsola_set_speed(float s);
int  wsola_push(const int16_t *in, int frames);
int  wsola_pull(int16_t *out, int frames);
int  wsola_input_capacity(void);
int  wsola_held(void);              /* input held and output waiting, in input frames (for sync) */
#ifdef __cplusplus
}
#endif
