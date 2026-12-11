#ifndef VG_TIME_H
#define VG_TIME_H

#include <time.h>
#include <stdint.h>

static inline uint64_t vg_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline double vg_ms_between(uint64_t a, uint64_t b)
{
    return (double)(b - a) / 1e6;
}

#endif
