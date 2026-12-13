/*
 * loadgen.c - the CPU starvation test.
 *
 * These threads run above every safety thread and simply compute. On a
 * system that schedules on priority alone they take the machine. On a system
 * with adaptive partitioning the safety partition still gets the budget it
 * was promised, and the deadline still holds. That difference is the demo.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <math.h>
#include <sched.h>
#include <pthread.h>
#include <time.h>
#include <sys/times.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_iso.h"
#include "vg_telemetry.h"

#define HOG_PRIORITY 55

static volatile int running = 1;
static double sink;

static int iso_level;
static long yield_ns = 100000;   /* 100 us, the polite load */

static void *hog(void *arg)
{
    struct sched_param sp;
    unsigned long i = (unsigned long)(uintptr_t)arg;
    double x = 1.0 + (double)(i % 7);

    sp.sched_priority = (iso_level > 0) ? iso_level : HOG_PRIORITY;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    while (running) {
        for (int k = 0; k < 200000; k++)
            x = x * 1.0000001 + 0.0000001;
        if (x > 1e9) x = 1.0;
        /* Yield for a moment every burst. A hog that never yields also
         * starves the serial driver, and then there is no console left to
         * read the result from. This still keeps the CPU busy and still
         * outranks everything below it. */
        if (yield_ns > 0) {
            struct timespec ts = { 0, yield_ns };
            nanosleep(&ts, NULL);
        }
    }
    sink = x;
    return NULL;
}

int main(int argc, char **argv)
{
    int threads = 0;
    int seconds = 0;
    int iso;
    vg_telemetry_t *tel;
    struct tms tms;
    clock_t cpu_last;
    uint64_t wall_last;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--yield-us") && i + 1 < argc) yield_ns = atol(argv[++i]) * 1000L;
    }
    if (threads <= 0) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        threads = (int)(ncpu > 0 ? ncpu * 2 : 4);
    }

    iso = vg_apply_priority_env("VG_PRIORITY");
    iso_level = (iso > 0) ? vg_priority_env("VG_PRIORITY") : -1;
    tel = vg_telemetry_open(0, 50);

    printf("loadgen: %d spinning threads at priority %d, partitions %s, yielding %ld us%s\n",
           threads, HOG_PRIORITY, iso > 0 ? "ON" : "OFF", yield_ns / 1000L,
           seconds > 0 ? "" : " (until killed)");
    fflush(stdout);

    for (int i = 0; i < threads; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, hog, (void *)(uintptr_t)i) != EOK) {
            fprintf(stderr, "loadgen: cannot start thread %d\n", i);
            return 1;
        }
        pthread_detach(t);
    }

    cpu_last  = times(&tms);
    wall_last = vg_now_ns();

    for (;;) {
        uint64_t now;
        sleep(1);
        now = vg_now_ns();

        clock_t c = times(&tms);
        long hz = sysconf(_SC_CLK_TCK);
        double cpu_s  = (double)(c - cpu_last) / (double)hz;
        double wall_s = (double)(now - wall_last) / 1e9;
        double pct = 100.0 * cpu_s / (wall_s > 0 ? wall_s : 1.0);

        if (tel)
            tel->hog_cpu_pct = pct;      /* one writer, one field */

        printf("loadgen: %.0f%% of one core across %d threads\n", pct, threads);
        fflush(stdout);

        cpu_last  = c;
        wall_last = now;

        if (seconds > 0 && --seconds == 0) {
            running = 0;
            printf("loadgen: released the CPU\n");
            fflush(stdout);
            return 0;
        }
    }
    return 0;
}
