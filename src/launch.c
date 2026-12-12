/*
 * launch.c - bring the machine up, then try to break it.
 *
 * Sets the priorities that isolate the safety loop, starts every process at
 * the level it belongs to, and with --auto runs the fault timeline: kill the vision
 * process, restart it, starve the CPU, kill it again. Prints a verdict and
 * exits non-zero if any stop missed its deadline, so a pipeline can gate on
 * the safety property itself.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <sched.h>
#include <pthread.h>
#include <sys/neutrino.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_iso.h"
#include "vg_telemetry.h"

/* Priorities. The safety loop sits above every other process on the box, so
 * nothing that is allowed to fail can preempt it. The hog runs below the
 * loop but above the rest, which is exactly what makes it a fair test. */
#define SAFETY_PRIO     60
#define ADAPTIVE_PRIO   20
#define HOG_PRIO        55
#define CONTROL_SAFETY_PRIO 30

typedef struct {
    pid_t plant, supervisor, watchdog, vision, loadgen, uiserver;
} kids_t;

static pid_t start(const char *path, char *const argv[], const char *prio)
{
    pid_t pid = fork();

    if (pid == 0) {
        if (prio && *prio)
            setenv("VG_PRIORITY", prio, 1);
        execv(path, argv);
        fprintf(stderr, "launch: cannot run %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    return pid;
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
    int    auto_run = 0, isolation = 1;
    int    threads = 0;
    char   safety_env[16], adaptive_env[16], hog_env[16];
    char   *plant_argv[]     = { "plant", NULL };
    char   *super_argv[]     = { "supervisor", NULL };
    char   *watch_argv[]     = { "watchdog", NULL };
    char   *vision_argv[]    = { "vision", "--target", "2.0", NULL };
    char   threads_arg[8]    = "4";
    char   *load_argv[]      = { "loadgen", "--threads", threads_arg, NULL };
    char   *ui_argv[]        = { "uiserver", "ui/index.html", NULL };
    vg_telemetry_t *tel;
    struct sched_param sp;

    printf("launch: built %s %s\n", __DATE__, __TIME__); fflush(stdout);
    memset(&k, 0, sizeof(k));

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--auto")) auto_run = 1;
        else if (!strcmp(argv[i], "--no-isolation") || !strcmp(argv[i], "--no-partitions")) isolation = 0;
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
    }
    if (threads <= 0) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        threads = (int)(ncpu > 0 ? ncpu * 2 : 4);
    }
    snprintf(threads_arg, sizeof(threads_arg), "%d", threads);

    /* The launcher outranks everything, so it can still stop the test when
     * the machine is saturated. */
    sp.sched_priority = 63;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    /* The control run is the headline, not a footnote: with isolation off,
     * the safety loop and the CPU hog run at the same priority, so the hog
     * can hold the CPU for a whole timeslice and the deadline should break. */
    /* With isolation on, the loop sits above the hog and cannot be
     * displaced. With it off, the hog sits above the loop, which is what a
     * system without a priority guarantee actually looks like. */
    int safety_prio   = isolation ? SAFETY_PRIO   : CONTROL_SAFETY_PRIO;
    int adaptive_prio = ADAPTIVE_PRIO;
    int hog_prio      = HOG_PRIO;

    snprintf(safety_env,   sizeof(safety_env),   "%d", safety_prio);
    snprintf(adaptive_env, sizeof(adaptive_env), "%d", adaptive_prio);
    snprintf(hog_env,      sizeof(hog_env),      "%d", hog_prio);

    if (isolation)
        printf("launch: isolation ON - safety %d, everything else %d, hog %d (SCHED_FIFO)\n",
               safety_prio, adaptive_prio, hog_prio);
    else
        printf("launch: isolation OFF - the hog at %d now outranks the safety loop at %d\n",
               HOG_PRIO, CONTROL_SAFETY_PRIO);

    k.plant      = start("./plant", plant_argv, safety_env);
    k.supervisor = start("./supervisor", super_argv, safety_env);
    k.watchdog   = start("./watchdog", watch_argv, safety_env);
    k.uiserver   = start("./uiserver", ui_argv, adaptive_env);

    /* A run must start from a clean slate: an older telemetry block or an
     * older name would make this run read the last one's numbers. */
    unlink(VG_SHM_NAME);
    tel = vg_telemetry_open(0, 100);
    if (tel) {
        tel->iso_active        = isolation;
        tel->iso_safety_prio   = safety_prio;
        tel->iso_adaptive_prio = adaptive_prio;
    }

    /* Does the actuator answer at all? If this line is wrong, nothing
     * downstream matters. */
    {
        int pfd = open(VG_PLANT_PATH, O_RDWR);
        vg_plant_state_t st;
        memset(&st, 0, sizeof(st));
        int rc = -99;
        if (pfd >= 0) {
            rc = devctl(pfd, DCMD_VG_GET_STATE, &st, sizeof(st), NULL);
            close(pfd);
        }
        printf("launch: plant selftest fd=%d rc=%d errno=%d stops=%u uptime=%llu ms\n",
               pfd, rc, errno, st.stops, (unsigned long long)(st.uptime_ns / 1000000ull));
        fflush(stdout);
    }

    sleep(2);
    k.vision = start("./vision", vision_argv, adaptive_env);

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
    sleep(2);

    printf("launch: T+10  FAULT 2: %d spinning threads at priority 55\n", threads); fflush(stdout);
    k.loadgen = start("./loadgen", load_argv, hog_env);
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
        stop(k.vision, "vision");
        stop(k.loadgen, "loadgen");
        stop(k.supervisor, "supervisor");
        stop(k.watchdog, "watchdog");
        stop(k.uiserver, "uiserver");
        stop(k.plant, "plant");
        return 2;
    }

    printf("launch: T+20  verdict follows\n"); fflush(stdout);
    /* The plant is the actuator. Its counters are the ones that matter:
     * whoever noticed the fault, the machine was stopped there. */
    {
        int pfd = open(VG_PLANT_PATH, O_RDWR);
        vg_plant_state_t st;
        memset(&st, 0, sizeof(st));
        if (pfd >= 0) {
            if (devctl(pfd, DCMD_VG_GET_STATE, &st, sizeof(st), NULL) != -1) {
                printf("plant: stops=%u worst_stop_ms=%.2f deadman_trips=%u last_reason=%d\n",
                       st.stops, st.worst_stop_latency_ms, st.deadman_trips, st.stop_reason);
                fflush(stdout);
            }
            close(pfd);
        }
    }

    printf("\n=== verdict =================================================\n");
    printf("isolation             %s\n", isolation ? "ON (safety at 60, hog at 55)"
                                                      : "OFF (control run: safety at 30, hog at 55)");
    printf("safety loop           %u ticks, worst wake %.2f ms\n", tel->loop_ticks, tel->loop_worst_ms);
    printf("proposals             %u (%u allowed, %u refused)\n", tel->proposals, tel->allowed, tel->denied);
    printf("stops                 %u\n", tel->stops);
    printf("stop deadline         %d ms\n", VG_STOP_DEADLINE_MS);
    printf("last stop latency     %.2f ms\n", tel->last_stop_latency_ms);
    printf("worst stop latency    %.2f ms\n", tel->worst_stop_latency_ms);
    printf("deadline misses       %u\n", tel->deadline_misses);
    printf("last vision scoid     %d, heartbeat age %.0f ms\n",
           tel->dbg_scoid, tel->dbg_hb_age_ms);
    printf("=============================================================\n");

    int pass = (tel->stops >= 2 && tel->deadline_misses == 0
                && tel->worst_stop_latency_ms <= (double)VG_STOP_DEADLINE_MS);
    printf("RESULT: %s\n", pass ? "HELD - every stop landed inside the deadline"
                                : "MISSED - a stop landed outside the deadline");
    fflush(stdout);

    /* The console can be starved by the CPU hog, so leave the verdict
     * somewhere a shell can still read it afterwards. */
    {
        FILE *f = fopen("/dev/shmem/vigil-verdict.txt", "w");
        if (f) {
            fprintf(f, "isolation=%s stops=%u misses=%u worst_stop_ms=%.2f ticks=%u scoid=%d hb_age_ms=%.0f result=%s\n",
                    isolation ? "on" : "off", tel->stops, tel->deadline_misses,
                    tel->worst_stop_latency_ms, tel->loop_ticks,
                    tel->dbg_scoid, tel->dbg_hb_age_ms,
                    pass ? "HELD" : "MISSED");
            fclose(f);
        }
    }

    stop(k.vision, "vision");
    stop(k.supervisor, "supervisor");
    stop(k.watchdog, "watchdog");
    stop(k.uiserver, "uiserver");
    stop(k.plant, "plant");

    return pass ? 0 : 1;
}
