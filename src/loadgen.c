/*
 * loadgen.c - the CPU starvation test.
 *
 * These threads run above the safety loop and simply compute. They are the
 * load a fixed-priority scheduler is supposed to survive: at priority 55
 * they are ready to run at every instant, and a thread at 60 that becomes
 * ready takes the CPU from them anyway. That is the whole claim, and this is
 * the load it is claimed against.
 *
 * Two flavours, and the difference between them is the experiment:
 *
 *   --yield-us 100   the polite hog. It sleeps 100 us in every millisecond,
 *                    which leaves windows a lower-priority loop can use.
 *                    This is what the recorded matrix mostly runs.
 *   --yield-us 0     the hog that never yields. Nothing below it runs at
 *                    all until it stops, including the serial driver, so it
 *                    has to be bounded in time (--run-ms) for anything to
 *                    be read afterwards. Each thread watches its own clock
 *                    and exits by itself: a thread waiting on a flag cannot
 *                    run to clear it while the hogs hold the CPU.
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
static vg_telemetry_t *tel;      /* one block, every thread writes its own field */

static int iso_level;
static long yield_ns = 100000;   /* 100 us, the polite load */
static uint64_t run_ns;          /* 0 = until killed, else the window    */

static void *hog(void *arg)
{
    struct sched_param sp;
    unsigned long i = (unsigned long)(uintptr_t)arg;
    double x = 1.0 + (double)(i % 7);

    sp.sched_priority = (iso_level > 0) ? iso_level : HOG_PRIORITY;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    /* Say so from inside the thread that is about to hold the CPU. A count
     * of threads that were created is not a count of threads that are
     * running, and the launcher waits on this one before it injects. */
    if (tel)
        __sync_fetch_and_add(&tel->hog_running, 1u);

    uint64_t t_end = run_ns ? vg_now_ns() + run_ns : 0;

    while (running) {
        for (int k = 0; k < 20000; k++)
            x = x * 1.0000001 + 0.0000001;
        if (x > 1e9) x = 1.0;
        /* Bounded in time, on this thread's own clock. Nothing else can
         * release it: with no yields and no priority above it, there is no
         * thread left that would get to set a flag. */
        if (t_end && vg_now_ns() >= t_end)
            break;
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
    struct tms tms;
    clock_t cpu_last;
    uint64_t wall_last;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--yield-us") && i + 1 < argc) yield_ns = atol(argv[++i]) * 1000L;
        else if (!strcmp(argv[i], "--run-ms") && i + 1 < argc) run_ns = (uint64_t)atoll(argv[++i]) * 1000000ull;
    }
    if (threads <= 0) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        threads = (int)(ncpu > 0 ? ncpu * 2 : 4);
    }

    iso = vg_apply_priority_env("VG_PRIORITY");
    iso_level = (iso > 0) ? vg_priority_env("VG_PRIORITY") : -1;
    tel = vg_telemetry_open(0, 50);
    /* Say the hog is up before the threads that will take the CPU exist.
     * Once they are spinning at 55 with no yields, nothing below them runs,
     * and that includes this thread's own next line. */
    if (tel)
        tel->hog_threads = (uint32_t)threads;

    printf("loadgen: %d spinning threads at priority %d, priority gap %s, yielding %ld us, %s\n",
           threads, HOG_PRIORITY, iso > 0 ? "ON" : "OFF", yield_ns / 1000L,
           run_ns ? "bounded window" : (seconds > 0 ? "until the timer runs out" : "until killed"));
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

    if (run_ns) {
        /* The threads release themselves; this one only has to outlive the
         * window and leave a line behind that says so. */
        struct timespec w = { (time_t)(run_ns / 1000000000ull),
                              (long)(run_ns % 1000000000ull) };
        nanosleep(&w, NULL);
        usleep(200000);
        printf("loadgen: window closed, every thread released the CPU\n");
        fflush(stdout);
        return 0;
    }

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
