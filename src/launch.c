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
    int    stall_fault = 0;
    char   safety_env[16], adaptive_env[16], hog_env[16];
    char   *plant_argv[]     = { "plant", NULL };
    char   *super_argv[]     = { "supervisor", NULL };
    char   *watch_argv[]     = { "watchdog", NULL };
    char   *vision_argv[]    = { "vision", "--sweep", "1.9", "9", NULL };
    char   *stall_argv[]     = { "vision", "--sweep", "1.9", "9", "--stall", "13.3", NULL };
    char   threads_arg[8]    = "4";
    char   *load_argv[]      = { "loadgen", "--threads", threads_arg, NULL };
    char   *ui_argv[]        = { "uiserver", "ui/index.html", NULL };
    vg_telemetry_t *tel;
    vg_plant_state_t pst;
    struct sched_param sp;

    printf("launch: built %s %s\n", __DATE__, __TIME__); fflush(stdout);
    memset(&k, 0, sizeof(k));

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--auto")) auto_run = 1;
        else if (!strcmp(argv[i], "--no-isolation") || !strcmp(argv[i], "--no-partitions")) isolation = 0;
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fault") && i + 1 < argc)
            stall_fault = !strcmp(argv[++i], "stall");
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

    /* The block is made here, before anything else starts. Every process in
     * the run, including the plant, has to find the same one: a run that
     * unlinks this after a child has mapped it leaves that child publishing
     * into a block nobody reads, which is what happened to the actuator's
     * counters. */
    unlink(VG_SHM_NAME);
    tel = vg_telemetry_open(1, 1);
    if (tel) {
        memset(tel, 0, sizeof(*tel));
        tel->iso_active        = isolation;
        tel->iso_safety_prio   = safety_prio;
        tel->iso_adaptive_prio = adaptive_prio;
    } else {
        fprintf(stderr, "launch: cannot create the telemetry block: %s\n", strerror(errno));
    }

    k.plant      = start("./plant", plant_argv, safety_env);
    k.supervisor = start("./supervisor", super_argv, safety_env);
    k.watchdog   = start("./watchdog", watch_argv, safety_env);
    k.uiserver   = start("./uiserver", ui_argv, adaptive_env);

    /* Does the actuator answer at all? If this line is wrong, nothing
     * downstream matters. */
    {
        int pfd = open(VG_PLANT_PATH, O_RDWR);
        vg_plant_state_t st;
        memset(&st, 0, sizeof(st));
        int rc = -99;
        if (pfd >= 0) {
            rc = vg_plant_state(pfd, &st);
            close(pfd);
        }
        printf("launch: plant selftest fd=%d rc=%d errno=%d stops=%u uptime=%llu ms\n",
               pfd, rc, errno, st.stops, (unsigned long long)(st.uptime_ns / 1000000ull));
        fflush(stdout);
    }

    sleep(2);
    k.vision = start("./vision", stall_fault ? stall_argv : vision_argv, adaptive_env);

    if (!auto_run) {
        printf("launch: running. Kill the vision process, or start loadgen, when you are ready.\n");
        fflush(stdout);
        for (;;) pause();
    }

    printf("launch: T+0   machine running under vision control\n"); fflush(stdout);
    sleep(6);
    if (stall_fault) {
        /* Held back until the CPU is already taken. A planner that goes
         * quiet on an idle machine proves nothing: any scheduler notices it.
         * The fault is timed to land three seconds into the starvation, so
         * the deadline has to be met by a loop that can still get the CPU. */
        printf("launch: T+6   the planner is still answering\n"); fflush(stdout);
    } else {
        printf("launch: T+6   FAULT 1: killing the vision process\n"); fflush(stdout);
        stop(k.vision, "vision");
        k.vision = -1;
        sleep(2);

        printf("launch: T+8   restarting vision\n"); fflush(stdout);
        k.vision = start("./vision", vision_argv, adaptive_env);
    }
    sleep(2);

    printf("launch: T+10  FAULT 2: %d spinning threads at priority 55\n", threads); fflush(stdout);
    k.loadgen = start("./loadgen", load_argv, hog_env);
    sleep(4);

    if (stall_fault) {
        printf("launch: T+12  the planner is still answering, and the CPU is fully taken\n");
        fflush(stdout);
        usleep(1300000);                 /* T+13.3: the fault lands under load */
        printf("launch: T+13  FAULT 1: the planner goes quiet, still alive\n");
        fflush(stdout);
    } else {
        printf("launch: T+14  FAULT 3: killing the vision process while the CPU is starved\n"); fflush(stdout);
        stop(k.vision, "vision");
        k.vision = -1;
    }
    sleep(6);

    printf("launch: T+19  releasing the CPU\n"); fflush(stdout);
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
    /* The actuator's counters come from the block the plant writes, so the
     * verdict and the interface read the same numbers. */
    memset(&pst, 0, sizeof(pst));
    pst.stops                 = tel->plant_stops;
    pst.deadman_trips         = tel->plant_deadman;
    pst.commands              = tel->plant_commands;
    pst.refused               = tel->plant_refused;
    pst.last_stop_latency_ms  = tel->plant_last_stop_ms;
    pst.worst_stop_latency_ms = tel->plant_worst_stop_ms;
    pst.stop_reason           = tel->plant_reason;
    printf("plant: commands=%u refused=%u stops=%u worst_stop_ms=%.2f deadman_trips=%u last_reason=%d\n",
           pst.commands, pst.refused, pst.stops, pst.worst_stop_latency_ms,
           pst.deadman_trips, pst.stop_reason);
    fflush(stdout);

    printf("\n=== verdict =================================================\n");
    printf("fault                 %s\n", stall_fault ? "the planner goes quiet and stays alive"
                                                        : "the planner is killed");
    printf("isolation             %s\n", isolation ? "ON (safety at 60, hog at 55)"
                                                      : "OFF (control run: safety at 30, hog at 55)");
    printf("safety loop           %u ticks, worst wake %.2f ms\n", tel->loop_ticks, tel->loop_worst_ms);
    printf("proposals             %u (%u allowed, %u refused)\n", tel->proposals, tel->allowed, tel->denied);
    printf("stops at the actuator %u (deadman trips %u)\n", pst.stops, pst.deadman_trips);
    printf("loop latches          %u (disconnects seen %u, vision registrations %u)\n",
           tel->latches, tel->disconnects, tel->registrations);
    printf("stop deadline         %d ms\n", VG_STOP_DEADLINE_MS);
    printf("fault to decision     %.2f ms\n", tel->stop_detect_ms);
    printf("decision to zero      %.2f ms\n", pst.last_stop_latency_ms);
    printf("worst decision to zero %.2f ms\n", pst.worst_stop_latency_ms);
    printf("deadline misses       %u\n", tel->deadline_misses);
    printf("commands after stop   %s\n",
           tel->latches == 0 ? "not applicable (the loop never latched)"
                             : (tel->allowed == tel->allowed_at_latch
                                ? "none" : "SOME (the latch was bypassed)"));
    printf("last vision scoid     %d, heartbeat age %.0f ms\n",
           tel->dbg_scoid, tel->dbg_hb_age_ms);
    printf("=============================================================\n");

    int pass = (pst.stops >= 1
                && pst.worst_stop_latency_ms <= (double)VG_STOP_DEADLINE_MS
                && tel->deadline_misses == 0
                && (tel->latches == 0 || tel->allowed == tel->allowed_at_latch));
    printf("RESULT: %s\n", pass ? "HELD - the actuator was at zero inside the deadline and stayed there"
                                : "MISSED - a stop landed outside the deadline, or the machine was taken back");
    fflush(stdout);

    /* The console can be starved by the CPU hog, so leave the verdict
     * somewhere a shell can still read it afterwards. */
    {
        FILE *f = fopen("/dev/shmem/vigil-verdict.txt", "w");
        if (f) {
            fprintf(f, "fault=%s isolation=%s stops=%u deadman=%u latches=%u disconnects=%u "
                       "detect_ms=%.2f stop_ms=%.2f worst_stop_ms=%.2f cmds=%u ticks=%u scoid=%d hb_age_ms=%.0f result=%s\n",
                    stall_fault ? "stall" : "kill", isolation ? "on" : "off",
                    pst.stops, pst.deadman_trips,
                    tel->latches, tel->disconnects, tel->stop_detect_ms,
                    pst.last_stop_latency_ms, pst.worst_stop_latency_ms, pst.commands,
                    tel->loop_ticks, tel->dbg_scoid, tel->dbg_hb_age_ms,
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
