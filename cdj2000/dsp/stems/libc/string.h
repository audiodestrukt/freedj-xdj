/* The few of string.h our DSP program has (dsp/stems/main.c defines them):
   for the vendored decoders, built freestanding. */
#pragma once
typedef __SIZE_TYPE__ size_t;
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
