// The deck's microsecond clock, for host builds of deck code (tools/).
#pragma once
#include <stdint.h>
#include <time.h>
static inline int64_t tmu_us64(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
