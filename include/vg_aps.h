/*
 * Adaptive partitioning helpers.
 *
 * The QNX adaptive partitioning scheduler divides CPU by budget, not by
 * priority. A thread in a partition with a guaranteed budget keeps running
 * even when a higher priority thread in another partition is spinning.
 */
#ifndef VG_APS_H
#define VG_APS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/neutrino.h>
#include <sys/sched_aps.h>

/* Join the partition whose numeric id is in the named environment variable.
 * Returns 1 when joined, 0 when the variable is absent, -1 on failure. */
static inline int vg_join_partition_env(const char *envname)
{
    const char *s = getenv(envname);
    sched_aps_join_parms j;

    if (s == NULL || *s == '\0')
        return 0;

    memset(&j, 0, sizeof(j));
    j.id  = (int)atoi(s);
    j.pid = 0;
    j.tid = 0;

    if (SchedCtl(SCHED_APS_JOIN_PARTITION, &j, sizeof(j)) != EOK) {
        fprintf(stderr, "aps: join partition %d failed: %s\n", j.id, strerror(errno));
        return -1;
    }
    return 1;
}

/* Create a partition and hand back its id. Returns 0 on success. */
static inline int vg_create_partition(const char *name, int budget_percent,
                                      int critical_budget_ms, int *id_out)
{
    sched_aps_create_parms p;

    memset(&p, 0, sizeof(p));
    p.budget_percent     = budget_percent;
    p.critical_budget_ms = critical_budget_ms;
    p.name               = name;

    if (SchedCtl(SCHED_APS_CREATE_PARTITION, &p, sizeof(p)) != EOK) {
        fprintf(stderr, "aps: create partition %s failed: %s\n", name, strerror(errno));
        return -1;
    }
    *id_out = p.id;
    return 0;
}

#endif /* VG_APS_H */
