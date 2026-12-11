/*
 * launch.c - bring the machine up, then try to break it.
 *
 * Creates the adaptive partitions, starts every process into the partition it
 * belongs to, and with --auto runs the fault timeline: kill the vision
 * process, restart it, starve the CPU, kill it again. Prints a verdict and
 * exits non-zero if any stop missed its deadline, so a pipeline can gate on
 * the safety property itself.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sched.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/sched_aps.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_aps.h"
#include "vg_telemetry.h"

#define SAFETY_BUDGET   25
#define ADAPTIVE_BUDGET 70

typedef struct {
    pid_t plant, supervisor, watchdog, vision, loadgen, uiserver;
    int   safety_id, adaptive_id;
} kids_t;

static pid_t start(const char *path, char *const argv[], const char *part)
{
    pid_t pid = fork();

    if (pid == 0) {
        if (part && *part)
            setenv("VG_PARTITION_ID", part, 1);
        execv(path, argv);
        fprintf(stderr, "launch: cannot run %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    return pid;
}

static void join(pid_t pid, int partition_id, const char *who)
{
    sched_aps_join_parms j;

    if (pid <= 0 || partition_id < 0)
        return;
    memset(&j, 0, sizeof(j));
    j.id  = partition_id;
    j.pid = pid;
    j.tid = -1;
    if (SchedCtl(SCHED_APS_JOIN_PARTITION, &j, sizeof(j)) != EOK)
        fprintf(stderr, "launch: could not put %s in partition %d: %s\n",
                who, partition_id, strerror(errno));
}

static void stop(pid_t pid, const char *who)
{
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        printf("launch: %s stopped\n", who);
        fflush(stdout);
    }
}

int main(int argc, char **argv)
{
    kids_t k;
    int    auto_run = 0, partitions = 1;
    int    threads = 0;
    char   safety_env[16], adaptive_env[16];
    char   *plant_argv[]     = { "plant", NULL };
    char   *super_argv[]     = { "supervisor", NULL };
    char   *watch_argv[]     = { "watchdog", NULL };
    char   *vision_argv[]    = { "vision", "--target", "2.0", NULL };
    char   *load_argv[]      = { "loadgen", "--threads", "4", NULL };
    char   *ui_argv[]        = { "uiserver", "ui/index.html", NULL };
    vg_telemetry_t *tel;
    struct sched_param sp;

    memset(&k, 0, sizeof(k));
    k.safety_id = k.adaptive_id = -1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--auto")) auto_run = 1;
        else if (!strcmp(argv[i], "--no-partitions")) partitions = 0;
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
    }
    if (threads <= 0) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        threads = (int)(ncpu > 0 ? ncpu * 2 : 4);
    }
    snprintf(load_argv[2], 8, "%d", threads);

    /* The launcher outranks everything, so it can still stop the test when
     * the machine is saturated. */
    sp.sched_priority = 63;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    if (partitions) {
        if (vg_create_partition("safety", SAFETY_BUDGET, 5, &k.safety_id) != 0
            || vg_create_partition("adaptive", ADAPTIVE_BUDGET, 0, &k.adaptive_id) != 0) {
            fprintf(stderr, "launch: adaptive partitioning is not available on this image; "
                            "running without partitions\n");
            partitions = 0;
            k.safety_id = k.adaptive_id = -1;
        } else {
            printf("launch: partitions safety=%d (%d%%) adaptive=%d (%d%%)\n",
                   k.safety_id, SAFETY_BUDGET, k.adaptive_id, ADAPTIVE_BUDGET);
        }
    }
    snprintf(safety_env, sizeof(safety_env), "%d", k.safety_id);
    snprintf(adaptive_env, sizeof(adaptive_env), "%d", k.adaptive_id);

    k.plant      = start("./plant", plant_argv, safety_env);
    k.supervisor = start("./supervisor", super_argv, safety_env);
    k.watchdog   = start("./watchdog", watch_argv, safety_env);
    k.uiserver   = start("./uiserver", ui_argv, adaptive_env);

    join(k.plant, k.safety_id, "plant");
    join(k.supervisor, k.safety_id, "supervisor");
    join(k.watchdog, k.safety_id, "watchdog");
    join(k.uiserver, k.adaptive_id, "uiserver");

    tel = vg_telemetry_open(0, 100);
    if (tel) {
        tel->partition_safety   = k.safety_id;
        tel->partition_adaptive = k.adaptive_id;
        tel->aps_present        = partitions;
    }

    sleep(2);
    k.vision = start("./vision", vision_argv, adaptive_env);
    join(k.vision, k.adaptive_id, "vision");

    if (!auto_run) {
        printf("launch: running. Kill the vision process, or start loadgen, when you are ready.\n");
        fflush(stdout);
        for (;;) pause();
    }

    printf("launch: T+0   machine running under vision control\n"); fflush(stdout);
    sleep(6);
    printf("launch: T+6   FAULT 1: killing the vision process\n"); fflush(stdout);
    stop(k.vision, "vision");
    k.vision = -1;
    sleep(2);

    printf("launch: T+8   restarting vision\n"); fflush(stdout);
    k.vision = start("./vision", vision_argv, adaptive_env);
    join(k.vision, k.adaptive_id, "vision");
    sleep(2);

    printf("launch: T+10  FAULT 2: %d spinning threads at priority 55\n", threads); fflush(stdout);
    k.loadgen = start("./loadgen", load_argv, adaptive_env);
    join(k.loadgen, k.adaptive_id, "loadgen");
    sleep(4);

    printf("launch: T+14  FAULT 3: killing the vision process while the CPU is starved\n"); fflush(stdout);
    stop(k.vision, "vision");
    k.vision = -1;
    sleep(4);

    printf("launch: T+18  releasing the CPU\n"); fflush(stdout);
    stop(k.loadgen, "loadgen");
    k.loadgen = -1;
    sleep(2);

    if (!tel) {
        fprintf(stderr, "launch: no telemetry block, cannot judge\n");
        return 2;
    }

    printf("\n=== verdict =================================================\n");
    printf("partitions            %s\n", partitions ? "ON (safety 25%, adaptive 70%)" : "OFF (control run)");
    printf("safety loop           %u ticks, worst wake %.2f ms\n", tel->loop_ticks, tel->loop_worst_ms);
    printf("proposals             %u (%u allowed, %u refused)\n", tel->proposals, tel->allowed, tel->denied);
    printf("stops                 %u\n", tel->stops);
    printf("stop deadline         %d ms\n", VG_STOP_DEADLINE_MS);
    printf("last stop latency     %.2f ms\n", tel->last_stop_latency_ms);
    printf("worst stop latency    %.2f ms\n", tel->worst_stop_latency_ms);
    printf("deadline misses       %u\n", tel->deadline_misses);
    printf("=============================================================\n");

    int pass = (tel->stops >= 2 && tel->deadline_misses == 0
                && tel->worst_stop_latency_ms <= (double)VG_STOP_DEADLINE_MS);
    printf("RESULT: %s\n", pass ? "HELD - every stop landed inside the deadline"
                                : "MISSED - a stop landed outside the deadline");
    fflush(stdout);

    stop(k.vision, "vision");
    stop(k.supervisor, "supervisor");
    stop(k.watchdog, "watchdog");
    stop(k.uiserver, "uiserver");
    stop(k.plant, "plant");

    return pass ? 0 : 1;
}
