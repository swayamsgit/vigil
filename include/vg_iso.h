/*
 * Priority isolation for QNX 8.0.
 *
 * QNX 8.0 discontinued the adaptive partitioning scheduler (APS): the
 * header, the module and the SchedCtl commands are gone, and the release
 * notes list no replacement. The guarantee therefore comes from the
 * scheduler itself, which is what QNX has always done best: a thread at a
 * higher fixed priority runs whenever it is ready, and no lower priority
 * thread can take the CPU from it.
 *
 * So the safety loop runs SCHED_FIFO above everything else on the box, and
 * everything that is allowed to fail runs below it. VG_PRIORITY carries the
 * level from the launcher; when it is absent the process keeps its own.
 */
#ifndef VG_ISO_H
#define VG_ISO_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>

/* Take the priority named in the environment variable, SCHED_FIFO.
 * Returns 1 when applied, 0 when the variable is absent, -1 on failure. */
static inline int vg_apply_priority_env(const char *envname)
{
    const char *s = getenv(envname);
    struct sched_param sp;

    if (s == NULL || *s == '\0')
        return 0;

    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = atoi(s);

    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
        fprintf(stderr, "iso: priority %d refused: %s\n", sp.sched_priority, strerror(errno));
        return -1;
    }
    return 1;
}

/* Read the priority without applying it, for logging. */
static inline int vg_priority_env(const char *envname)
{
    const char *s = getenv(envname);
    return (s && *s) ? atoi(s) : -1;
}

#endif /* VG_ISO_H */
