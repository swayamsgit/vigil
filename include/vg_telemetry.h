#ifndef VG_TELEMETRY_H
#define VG_TELEMETRY_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "vigil.h"
#include "vg_time.h"

/* Map the shared telemetry block. create != 0 makes it. */
static inline vg_telemetry_t *vg_telemetry_open(int create, int retries)
{
    int fd = -1;

    for (int i = 0; i < (retries > 0 ? retries : 1); i++) {
        fd = shm_open(VG_SHM_NAME, create ? (O_CREAT | O_RDWR) : O_RDWR, 0666);
        if (fd >= 0)
            break;
        if (!create && i + 1 < retries)
            usleep(100000);
    }
    if (fd < 0)
        return NULL;

    if (create && ftruncate(fd, sizeof(vg_telemetry_t)) != 0) {
        close(fd);
        return NULL;
    }

    void *p = mmap(NULL, sizeof(vg_telemetry_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED)
        return NULL;
    return (vg_telemetry_t *)p;
}

static inline void vg_tel_begin(vg_telemetry_t *t)
{
    t->seq++;
}

static inline void vg_tel_end(vg_telemetry_t *t)
{
    t->seq++;
}

static inline void vg_tel_event(vg_telemetry_t *t, int kind, int reason,
                                double latency_ms, double velocity, const char *text)
{
    vg_event_t *e = &t->events[t->event_head % VG_EVENT_RING];
    memset(e, 0, sizeof(*e));
    e->ts_ns      = vg_now_ns();
    e->kind       = kind;
    e->reason     = reason;
    e->latency_ms = latency_ms;
    e->velocity   = velocity;
    if (text)
        snprintf(e->text, VG_TEXT, "%s", text);
    t->event_head++;
}

#endif
