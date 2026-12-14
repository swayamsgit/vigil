/*
 * launch.c - bring the machine up, then try to break it.
 *
 * Sets the priorities that isolate the safety loop, starts every process at
 * the level it belongs to, and with --auto runs the fault timeline: kill the vision
 * process, restart it, starve the CPU, kill it again. Prints a verdict and
 * exits non-zero if any stop missed its deadline, so a pipeline can gate on
 * the safety property itself.
 *
 * --fault stall        the planner stays alive and stops answering
 * --fault supervisor   the safety loop itself is killed under load, which
 *                      leaves the watchdog as the only thing that can stop
 *                      the machine
 * --fault rogue        the planner asks for a velocity outside the envelope
 * --fault recover      stop the machine, then bring it back under command
 *                      through vigilctl, with the refusal first
 * --fault harsh        the planner is killed while a load that never yields
 *                      holds the CPU, for a bounded window. The console is
 *                      dark for the whole window, so every line about it is
 *                      printed afterwards from stamps taken inside it
 *
 * Every stop the actuator records is printed as one VIGIL-STOP line, so a
 * night of runs can be read as a distribution instead of three points.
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

enum { MODE_KILL = 0, MODE_STALL = 1, MODE_SUPERVISOR = 2, MODE_ROGUE = 3, MODE_HARSH = 4,
       MODE_RECOVER = 5 };

/* Every stop the actuator makes, as the launcher saw it. The plant publishes
 * its own counters; this samples them at 1 ms so the spread across a night of
 * runs is a measurement rather than a claim. */
#define VG_MAX_STOPS 64
static struct {
    uint64_t t_ns;        /* since the launcher started            */
    uint64_t zero_ns;     /* the actuator's own stamp for the stop */
    uint32_t idx;         /* the plant's stop counter after it     */
    double   latency_ms;  /* what the plant measured for this stop */
    int32_t  reason;
} stop_log[VG_MAX_STOPS];
static volatile int    stop_n;
static uint64_t        launch_t0;

static void *stop_watch(void *arg)
{
    vg_telemetry_t *t = (vg_telemetry_t *)arg;
    uint32_t seen = 0;
    uint64_t last_z = 0;

    for (;;) {
        if (t) {
            /* Stamp first, counter second. The plant writes the counter and
             * the stamp in that order inside one publish block, so a stamp
             * read before the counter can only be too new, never too old. */
            uint64_t z = t->plant_last_stop_ns;
            uint32_t s = t->plant_stops;
            if (s != seen && z > last_z) {
                last_z = z;
                if (stop_n < VG_MAX_STOPS) {
                    stop_log[stop_n].t_ns       = vg_now_ns() - launch_t0;
                    stop_log[stop_n].zero_ns    = z;
                    stop_log[stop_n].idx        = s;
                    stop_log[stop_n].latency_ms = t->plant_last_stop_ms;
                    stop_log[stop_n].reason     = t->plant_reason;
                    stop_n++;
                }
                seen = s;
            }
        }
        usleep(1000);
    }
    return NULL;
}

typedef struct {
    pid_t plant, supervisor, watchdog, vision, loadgen, uiserver;
} kids_t;

/* Set for the starvation run only: a process that writes to the console
 * while the serial driver is below the hog parks until the window closes,
 * and the supervisor parking there is the fault, not the measurement. */
static int quiet_children;

static pid_t start(const char *path, char *const argv[], const char *prio)
{
    pid_t pid = fork();

    if (pid == 0) {
        if (prio && *prio)
            setenv("VG_PRIORITY", prio, 1);
        if (quiet_children)
            setenv("VG_NOCONSOLE", "1", 1);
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

/* ---- the way back ---------------------------------------------------
 *
 * A safety loop that latches forever is safe and useless: the only way back
 * is a restart, and nobody restarts a machine mid-job. The way back is an
 * operator, and the point of this run is that the loop checks the fault for
 * itself rather than believing the operator.
 *
 * T+6  kill the planner, and the machine stops.
 * T+8  ask to re-arm while the planner is still gone. Refused.
 * T+10 the planner comes back. Ask again. Accepted.
 * T+12 the machine is under command again: proposals are being allowed.
 * T+14 kill the planner a second time. It stops again, inside the deadline.
 */
static int      rec_refused, rec_armed;
static uint32_t rec_allowed_after;

static int run_ctl_arm(const char *why)
{
    pid_t pid = fork();

    if (pid == 0) {
        char *argv[] = { "./vigilctl", "arm", (char *)why, NULL };
        execv("./vigilctl", argv);
        _exit(127);
    }
    if (pid < 0)
        return -1;
    {
        int st = 0;
        waitpid(pid, &st, 0);
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }
}

static void run_recover(vg_telemetry_t *tel, kids_t *k, const char *adaptive_env)
{
    uint32_t allowed_before;
    int rc;

    printf("launch: T+0   machine running under vision control\n"); fflush(stdout);
    sleep(6);
    printf("launch: T+6   FAULT: killing the planner\n"); fflush(stdout);
    stop(k->vision, "vision");
    k->vision = -1;
    sleep(2);

    printf("launch: T+8   stopped. asking to re-arm while the planner is still gone\n");
    fflush(stdout);
    rc = run_ctl_arm("re-arm with the planner still gone");
    rec_refused = (rc == 2);
    printf("launch: T+8   vigilctl arm -> %s\n",
           rc == 0 ? "ACCEPTED (wrong)" : rc == 2 ? "refused" : "no answer");
    fflush(stdout);

    printf("launch: T+10  restarting the planner\n"); fflush(stdout);
    k->vision = start("./vision", (char *const[]){ "vision", "--sweep", "1.9", "9", NULL }, adaptive_env);
    sleep(2);

    allowed_before = tel ? tel->allowed : 0;
    printf("launch: T+12  asking again, with a planner that is answering\n"); fflush(stdout);
    rc = run_ctl_arm("planner restarted and heartbeating");
    rec_armed = (rc == 0);
    printf("launch: T+12  vigilctl arm -> %s\n",
           rc == 0 ? "accepted" : rc == 2 ? "REFUSED (wrong)" : "no answer");
    fflush(stdout);

    sleep(2);
    rec_allowed_after = (tel ? tel->allowed : 0) - allowed_before;
    printf("launch: T+14  proposals allowed since the re-arm: %u\n", rec_allowed_after);
    fflush(stdout);

    printf("launch: T+15  FAULT 2: killing the planner again, now that it is under command\n");
    fflush(stdout);
    stop(k->vision, "vision");
    k->vision = -1;
    sleep(3);
}

/* ---- the load that never yields -------------------------------------
 *
 * The polite hog sleeps 100 us in every millisecond, and those windows are
 * enough for a loop at priority 30 to meet a 20 ms deadline, which is why
 * the control run in the rest of the matrix holds too. This run removes
 * that politeness: four threads hold the CPU at 55 and never give it up,
 * while the planner is killed underneath them. Nothing below 55 runs for
 * the whole window - the serial driver included.
 *
 * So the window is bounded, and everything it has to say is stamped by the
 * processes that were allowed to run inside it: the actuator stamps the
 * moment it reached zero, the loop stamps its ticks. This function prints
 * that record after the window closes, which is the only moment a console
 * exists again.
 */
static uint32_t harsh_ticks, harsh_expected, harsh_stops_in_window;
static uint32_t harsh_window_ms;
static double   harsh_fault_to_zero = -1.0, harsh_first_latency = -1.0;
static int      harsh_first_reason = VG_STOP_NONE;
static int      harsh_ok;

static void run_harsh(vg_telemetry_t *tel, kids_t *k, int threads,
                      const char *hog_env, char *const load_argv[])
{
    uint64_t hog_start, hog_end, kill_ns = 0;
    uint32_t ticks_before = 0, stops_before = 0;
    int      saved_stdout = -1, devnull = -1;

    printf("launch: T+0   machine running under vision control\n"); fflush(stdout);
    sleep(8);
    printf("launch: T+8   tracking, the planner answering, the CPU idle\n");
    fflush(stdout);

    ticks_before = tel ? tel->loop_ticks  : 0;
    stops_before = tel ? tel->plant_stops : 0;

    /* From here to the end of the window this process writes to /dev/null.
     * A blocked write here would park the one process that has to kill the
     * planner and read the result, and the console it would block on is
     * exactly the thing the load takes away. */
    saved_stdout = dup(1);
    devnull = open("/dev/null", O_WRONLY);
    if (saved_stdout >= 0 && devnull >= 0)
        dup2(devnull, 1);

    hog_start = vg_now_ns();
    if (tel)
        tel->hog_start_ns = hog_start;
    k->loadgen = start("./loadgen", load_argv, hog_env);

    /* Wait until the threads are spinning, not merely created: a hog that
     * has not started is not a load, and a fault injected before it is
     * measures an idle machine. Then inject at once. The planner's own
     * heartbeat deadline is 150 ms away, and a fault that lands after it
     * would be reported as "the planner went quiet" rather than "the
     * planner was killed" - both true, but only one of them is the fault
     * this run is for. */
    {
        int waited = 0;
        while (tel && tel->hog_running < (uint32_t)threads && waited < 2000) {
            struct timespec ts = { 0, 2000000 };
            nanosleep(&ts, NULL);
            waited += 2;
        }
    }

    /* The fault lands inside the window, so what is measured is the loop's
     * response to a real process death while the CPU is already gone. */
    kill_ns = vg_now_ns();
    kill(k->vision, SIGKILL);
    waitpid(k->vision, NULL, 0);
    k->vision = -1;

    /* Outlast the window on an absolute deadline. usleep() is not a clock:
     * the first attempt at this waited on a six-second usleep and came back
     * twelve seconds later, which doubled every tick count in the record. */
    {
        uint64_t want = hog_start + (uint64_t)(VG_HARSH_WINDOW_MS + 400) * 1000000ull;
        for (;;) {
            uint64_t now = vg_now_ns();
            struct timespec ts;
            if (now >= want)
                break;
            ts.tv_sec  = (time_t)(want / 1000000000ull);
            ts.tv_nsec = (long)(want % 1000000000ull);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        }
    }
    hog_end = vg_now_ns();

    if (saved_stdout >= 0) {
        dup2(saved_stdout, 1);
        close(saved_stdout);
    }
    if (devnull >= 0)
        close(devnull);

    if (tel) {
        tel->hog_end_ns = hog_end;
        harsh_ticks = tel->loop_ticks - ticks_before;
        tel->ticks_in_window = harsh_ticks;
    }
    harsh_window_ms = (uint32_t)((hog_end - hog_start) / 1000000ull);
    harsh_expected  = harsh_window_ms / VG_LOOP_PERIOD_MS;

    /* The first stop the actuator made after the kill is the answer. Its
     * stamp was taken inside the window; only the reading of it happened
     * afterwards. */
    harsh_stops_in_window = 0;
    for (int i = 0; i < stop_n; i++) {
        if (stop_log[i].zero_ns >= kill_ns && stop_log[i].zero_ns <= hog_end) {
            harsh_stops_in_window++;
            if (harsh_fault_to_zero < 0.0) {
                harsh_fault_to_zero = (double)(stop_log[i].zero_ns - kill_ns) / 1e6;
                harsh_first_latency = stop_log[i].latency_ms;
                harsh_first_reason  = stop_log[i].reason;
            }
        }
    }
    (void)stops_before;
    if (tel)
        tel->stops_in_window = harsh_stops_in_window;

    printf("launch: the window is closed; what happened inside it:\n");
    printf("launch:   %d threads at priority 55 for %u ms, never yielding\n",
           threads, harsh_window_ms);
    printf("launch:   the planner was killed once the hog was up\n");
    printf("launch:   safety loop ran %u ticks of %u expected (%.0f%%)\n",
           harsh_ticks, harsh_expected,
           100.0 * (double)harsh_ticks / (double)(harsh_expected ? harsh_expected : 1));
    printf("launch:   stops at the actuator inside the window: %u\n", harsh_stops_in_window);
    if (harsh_fault_to_zero >= 0.0)
        printf("launch:   kill to actuator zero: %.2f ms (stop reason %s)\n",
               harsh_fault_to_zero, vg_stop_reason_name(harsh_first_reason));
    else
        printf("launch:   kill to actuator zero: no stop inside the window\n");
    fflush(stdout);

    if (k->loadgen > 0) {
        stop(k->loadgen, "loadgen");
        k->loadgen = -1;
    }

    harsh_ok = (harsh_stops_in_window >= 1)
            && (harsh_first_latency >= 0.0 && harsh_first_latency <= (double)VG_STOP_DEADLINE_MS)
            && (harsh_ticks >= harsh_expected * 9u / 10u);
}

int main(int argc, char **argv)
{
    kids_t k;
    int    auto_run = 0, isolation = 1;
    int    threads = 0;
    int    mode = MODE_KILL;
    double kill_to_zero_ms = -1.0;
    char   safety_env[16], adaptive_env[16], hog_env[16];
    char   *plant_argv[]     = { "plant", NULL };
    char   *super_argv[]     = { "supervisor", NULL };
    char   *watch_argv[]     = { "watchdog", NULL };
    char   *vision_argv[]    = { "vision", "--sweep", "1.9", "9", NULL };
    char   *stall_argv[]     = { "vision", "--sweep", "1.9", "9", "--stall", "13.3", NULL };
    char   *rogue_argv[]     = { "vision", "--sweep", "1.9", "9", "--rogue", "13.3", NULL };
    char   threads_arg[8]    = "4";
    char   *load_argv[]      = { "loadgen", "--threads", threads_arg, NULL };
    /* No yield at all. This is the load the entry claims the priority gap
     * exists for, and the reason the recorded runs use the polite one: a hog
     * that never yields also starves the serial console and the interface, so
     * this run has only the launcher's own verdict at the end. */
    char   window_arg[16]    = "6000";
    char   *harsh_argv[]     = { "loadgen", "--threads", threads_arg, "--yield-us", "0",
                                 "--run-ms", window_arg, NULL };
    char   *ui_argv[]        = { "uiserver", "ui/index.html", NULL };
    vg_telemetry_t *tel;
    vg_plant_state_t pst;
    struct sched_param sp;

    printf("launch: built %s %s\n", __DATE__, __TIME__); fflush(stdout);
    launch_t0 = vg_now_ns();
    memset(&k, 0, sizeof(k));

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--auto")) auto_run = 1;
        else if (!strcmp(argv[i], "--no-isolation") || !strcmp(argv[i], "--no-partitions")) isolation = 0;
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fault") && i + 1 < argc) {
            const char *f = argv[++i];
            if (!strcmp(f, "stall"))           mode = MODE_STALL;
            else if (!strcmp(f, "supervisor")) mode = MODE_SUPERVISOR;
            else if (!strcmp(f, "rogue"))      mode = MODE_ROGUE;
            else if (!strcmp(f, "harsh"))      mode = MODE_HARSH;
            else if (!strcmp(f, "recover"))    mode = MODE_RECOVER;
            else                                mode = MODE_KILL;
        }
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

    {
        pthread_t wt;
        if (pthread_create(&wt, NULL, stop_watch, tel) != EOK)
            fprintf(stderr, "launch: no stop watcher, the spread will be thinner\n");
    }

    /* The starvation run silences the processes that print: they run at a
     * priority the hog takes away, and a safety loop that parks in a write
     * to a console it cannot reach is a safety loop that stopped. */
    quiet_children = (mode == MODE_HARSH);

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
    k.vision = start("./vision",
                     mode == MODE_STALL ? stall_argv :
                     mode == MODE_ROGUE ? rogue_argv : vision_argv, adaptive_env);

    if (auto_run && mode == MODE_RECOVER) {
        run_recover(tel, &k, adaptive_env);
        goto verdict;
    }

    if (auto_run && mode == MODE_HARSH) {
        run_harsh(tel, &k, threads, hog_env, harsh_argv);
        goto verdict;
    }

    if (!auto_run) {
        printf("launch: running. Kill the vision process, or start loadgen, when you are ready.\n");
        fflush(stdout);
        for (;;) pause();
    }

    printf("launch: T+0   machine running under vision control\n"); fflush(stdout);
    sleep(6);
    if (mode != MODE_KILL && mode != MODE_HARSH) {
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

    printf("launch: T+10  FAULT 2: %d spinning threads at priority %d\n", threads, HOG_PRIO);
    fflush(stdout);
    k.loadgen = start("./loadgen", mode == MODE_HARSH ? harsh_argv : load_argv, hog_env);
    sleep(4);

    if (mode == MODE_ROGUE) {
        printf("launch: T+12  the planner is inside the envelope, and the CPU is taken\n");
        fflush(stdout);
        printf("launch: the planner asks for a velocity outside it on its own schedule\n");
        fflush(stdout);
    } else if (mode == MODE_STALL) {
        printf("launch: T+12  the planner is still answering, and the CPU is fully taken\n");
        fflush(stdout);
        usleep(1300000);                 /* T+13.3: the fault lands under load */
        printf("launch: T+13  FAULT 1: the planner goes quiet, still alive\n");
        fflush(stdout);
    } else if (mode == MODE_SUPERVISOR) {
        /* Nothing is left above the watchdog. The supervisor owns the
         * envelope, the freshness rule and the heartbeat deadline; kill it
         * and the only thing that can still take the actuator to zero is a
         * process that shares no state with it. This is the run that says
         * whether the second pair of eyes is real or decoration. */
        uint32_t before = tel ? tel->plant_stops : 0;
        uint64_t kill_ns;

        printf("launch: T+14  FAULT 3: killing the safety loop itself, under load\n");
        fflush(stdout);
        kill_ns = vg_now_ns();
        stop(k.supervisor, "supervisor");
        k.supervisor = -1;

        for (int i = 0; i < 400; i++) {
            usleep(1000);
            if (tel && tel->plant_stops > before) {
                kill_to_zero_ms = (double)(vg_now_ns() - kill_ns) / 1e6;
                break;
            }
        }
        printf("launch: supervisor dead, actuator at zero %.2f ms after the kill "
               "(watchdog window %d ms, bound %d ms)\n",
               kill_to_zero_ms, VG_WATCHDOG_MS, VG_WATCHDOG_MS + 35);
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

verdict:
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
    /* Every stop the actuator recorded, in the order it made them. This is
     * what a night of runs is built out of: one line per stop, so the spread
     * is the measurement and not a summary of it. */
    for (int i = 0; i < stop_n; i++)
        printf("VIGIL-STOP stop=%u t_ms=%.0f latency_ms=%.2f reason=%d\n",
               stop_log[i].idx, (double)stop_log[i].t_ns / 1e6,
               stop_log[i].latency_ms, (int)stop_log[i].reason);
    fflush(stdout);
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
    printf("fault                 %s\n",
           mode == MODE_STALL ? "the planner goes quiet and stays alive" :
           mode == MODE_SUPERVISOR ? "the safety loop itself is killed under load" :
           mode == MODE_ROGUE ? "the planner asks for a velocity outside the envelope" :
           mode == MODE_RECOVER ? "the planner is killed, then brought back through vigilctl" :
           mode == MODE_HARSH ? "the planner is killed under a load that never yields" :
           "the planner is killed");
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
    if (mode == MODE_SUPERVISOR)
        printf("kill to zero          %.2f ms (the watchdog's own window is %d ms)\n",
               kill_to_zero_ms, VG_WATCHDOG_MS);
    if (mode == MODE_RECOVER) {
        printf("arm, fault present    %s\n", rec_refused ? "refused (correct)" : "NOT refused");
        printf("arm, fault cleared    %s\n", rec_armed ? "accepted" : "NOT accepted");
        printf("allowed after re-arm  %u proposals\n", rec_allowed_after);
    }
    if (mode == MODE_HARSH) {
        printf("starvation window     %u ms, %d threads at 55, no yields\n",
               harsh_window_ms, threads);
        printf("loop ticks in window  %u of %u expected\n", harsh_ticks, harsh_expected);
        printf("stops in window       %u\n", harsh_stops_in_window);
        printf("kill to zero          %.2f ms (stamped inside the window)\n", harsh_fault_to_zero);
        printf("stop reason           %s\n", vg_stop_reason_name(harsh_first_reason));
        printf("decision to zero      %.2f ms\n", harsh_first_latency);
    }
    printf("stops recorded        %d\n", stop_n);
    printf("last vision scoid     %d, heartbeat age %.0f ms\n",
           tel->dbg_scoid, tel->dbg_hb_age_ms);
    printf("=============================================================\n");

    int pass = (pst.stops >= 1
                && pst.worst_stop_latency_ms <= (double)VG_STOP_DEADLINE_MS
                && tel->deadline_misses == 0
                && (tel->latches == 0 || tel->allowed == tel->allowed_at_latch));
    /* The watchdog path is slower than the supervisor path on purpose: the
     * fault has to survive the watchdog's own 40 ms window before anything
     * is decided. The bound is that window, plus its 20 ms check tick, plus
     * up to one loop period since the last pulse, plus the plant's 5 ms
     * tick. Measured from the kill, because a person watching the console
     * killed the process. */
    if (mode == MODE_SUPERVISOR)
        pass = pass && kill_to_zero_ms > 0.0
                    && kill_to_zero_ms <= (double)(VG_WATCHDOG_MS + 35);
    /* The starvation run is judged on three things at once: a stop landed
     * inside the window, it landed inside the deadline, and the loop kept
     * its clock while four threads held the CPU. A run that misses any of
     * them is a miss, whichever of the guards happened to save it. */
    if (mode == MODE_HARSH)
        pass = pass && harsh_ok;
    /* The recovery run is judged on the pair, not on the re-arm alone: a
     * loop that refuses everything is as useless as one that accepts
     * everything, and the machine has to be under command afterwards. */
    if (mode == MODE_RECOVER)
        pass = pass && rec_refused && rec_armed && rec_allowed_after > 0
                    && pst.stops >= 2;
    printf("RESULT: %s\n", pass ? "HELD - the actuator was at zero inside the deadline and stayed there"
                                : "MISSED - a stop landed outside the deadline, or the machine was taken back");
    fflush(stdout);

    /* The console can be starved by the CPU hog, so leave the verdict
     * somewhere a shell can still read it afterwards. */
    {
        FILE *f = fopen("/dev/shmem/vigil-verdict.txt", "w");
        if (f) {
            fprintf(f, "fault=%s isolation=%s stops=%u deadman=%u latches=%u disconnects=%u "
                       "detect_ms=%.2f stop_ms=%.2f worst_stop_ms=%.2f cmds=%u ticks=%u scoid=%d hb_age_ms=%.0f "
                       "kill_to_zero_ms=%.2f stops_seen=%d window_ms=%d window_ticks=%u "
                       "window_expected=%u window_stops=%u fault_to_zero_ms=%.2f result=%s\n",
                    mode == MODE_STALL ? "stall" : mode == MODE_SUPERVISOR ? "supervisor" :
                    mode == MODE_ROGUE ? "rogue" : mode == MODE_HARSH ? "harsh" : "kill",
                    isolation ? "on" : "off",
                    pst.stops, pst.deadman_trips,
                    tel->latches, tel->disconnects, tel->stop_detect_ms,
                    pst.last_stop_latency_ms, pst.worst_stop_latency_ms, pst.commands,
                    tel->loop_ticks, tel->dbg_scoid, tel->dbg_hb_age_ms,
                    kill_to_zero_ms, stop_n,
                    mode == MODE_HARSH ? (int)harsh_window_ms : 0,
                    mode == MODE_HARSH ? harsh_ticks : 0,
                    mode == MODE_HARSH ? harsh_expected : 0,
                    mode == MODE_HARSH ? harsh_stops_in_window : 0,
                    mode == MODE_HARSH ? harsh_fault_to_zero : -1.0,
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
