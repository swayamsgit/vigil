/*
 * watchdog.c - the second pair of eyes.
 *
 * The supervisor promises to pulse us every control period. If the pulses
 * stop, the supervisor is gone or wedged, and this process is the one that
 * takes the actuator to zero. It holds its own authority with the plant, so
 * it does not depend on the supervisor being sane to act.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sched.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <devctl.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_telemetry.h"
#include "vg_iso.h"

static uint64_t last_alive_ns;

/* The watchdog's own clock. Waiting on a receive timeout is the obvious
 * way to do this, and it is the reason the last version never fired: the
 * timeout was never armed, so a silent supervisor looked exactly like a
 * busy one. A thread that sleeps and pulses is a clock that cannot be
 * disarmed by anything the supervisor does. */
/* How often the silence is checked. It has to be well inside the window it
 * watches, and well inside the plant's own 60 ms deadman behind it: at 20 ms
 * the check landed on the same tick as the deadman, and two of three kill runs
 * were stopped by the deadman instead of the watchdog. The window is still
 * 40 ms; this only stops the granularity of the check from deciding which
 * authority gets there first. */
#define VG_WATCHDOG_TICK_MS 5

static void *check_thread(void *arg)
{
    int      coid   = (int)(intptr_t)arg;
    uint64_t period = (uint64_t)VG_WATCHDOG_TICK_MS * 1000000ull;
    uint64_t next   = vg_now_ns() + period;

    for (;;) {
        struct timespec ts = { (time_t)(next / 1000000000ull),
                               (long)(next % 1000000000ull) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        MsgSendPulse(coid, SIGEV_PULSE_PRIO_INHERIT, VG_PULSE_TICK, 0);
        next += period;
        if (next + period < vg_now_ns())
            next = vg_now_ns() + period;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    name_attach_t *attach;
    struct sched_param sp;
    int plant_fd = -1;
    int iso;
    uint64_t trips = 0;
    int      tripped = 0;   /* one stop per supervisor death, not one per tick */
    vg_telemetry_t *tel;

    (void)argc; (void)argv;

    iso = vg_apply_priority_env("VG_PRIORITY");

    if (iso <= 0) {
        sp.sched_priority = 45;           /* above the supervisor by default */
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != EOK)
            fprintf(stderr, "watchdog: SCHED_FIFO refused: %s\n", strerror(errno));
    }

    for (int i = 0; i < 50 && plant_fd < 0; i++) {
        plant_fd = open(VG_PLANT_PATH, O_RDWR);
        if (plant_fd < 0)
            usleep(100000);
    }
    if (plant_fd < 0) {
        fprintf(stderr, "watchdog: cannot open %s: %s\n", VG_PLANT_PATH, strerror(errno));
        return 1;
    }
    {
        vg_register_devctl_t reg = { VG_ROLE_WATCHDOG, 0 };
        if (devctl(plant_fd, DCMD_VG_REGISTER, &reg, sizeof(reg), NULL) != EOK)
            fprintf(stderr, "watchdog: plant registration failed: %s\n", strerror(errno));
    }

    attach = name_attach(NULL, VG_WATCHDOG, 0);
    if (!attach) {
        fprintf(stderr, "watchdog: name_attach: %s\n", strerror(errno));
        return 1;
    }

    printf("watchdog: armed, %d ms silence trips it, checked every %d ms, partitions %s\n",
           VG_WATCHDOG_MS, VG_WATCHDOG_TICK_MS, iso > 0 ? "ON" : "OFF");
    fflush(stdout);

    /* Not armed until the supervisor has spoken once. A watchdog that trips
     * before the thing it watches has started is a watchdog that stops a
     * machine for being switched on. */
    tel = vg_telemetry_open(0, 100);
    if (!tel)
        fprintf(stderr, "watchdog: no telemetry block: %s\n", strerror(errno));

    last_alive_ns = 0;
    {
        pthread_t tid;
        int coid = ConnectAttach(0, 0, attach->chid, _NTO_SIDE_CHANNEL, 0);

        if (coid < 0) {
            fprintf(stderr, "watchdog: no self connection: %s\n", strerror(errno));
        } else if (pthread_create(&tid, NULL, check_thread, (void *)(intptr_t)coid) != EOK) {
            fprintf(stderr, "watchdog: no check thread: %s\n", strerror(errno));
        }
    }

    for (;;) {
        struct _pulse pulse;
        int rcvid = MsgReceive(attach->chid, &pulse, sizeof(pulse), NULL);

        if (rcvid != 0)
            continue;                       /* nothing else talks to us */

        if (pulse.code == VG_PULSE_TICK) {
            uint64_t now = vg_now_ns();

            /* A stop is an event, not a state to keep re-asserting. Before
             * this latch the watchdog re-issued the stop on every check tick
             * for as long as the supervisor stayed dead: harmless at the
             * actuator, which was already at zero, but it buried the one
             * stop that mattered under hundreds of copies and made the
             * measured latency grow with every tick. One trip, then wait for
             * the supervisor to speak again before arming. */
            if (!tripped && last_alive_ns != 0
                && now - last_alive_ns > (uint64_t)VG_WATCHDOG_MS * 1000000ull) {
                vg_actuator_cmd_t cmd;
                vg_plant_state_t  st;

                /* The supervisor stamps the moment it decided. This is the
                 * same stamp: the watchdog's 40 ms window is part of the
                 * fault, not part of the stop. */
                uint64_t trigger = now;

                tripped = 1;
                memset(&cmd, 0, sizeof(cmd));
                cmd.velocity   = 0.0;
                cmd.generation = VG_STOP_WATCHDOG;
                cmd.trigger_ns = trigger;

                if (tel) {
                    /* The same channel the supervisor uses, so the stop does
                     * not depend on the supervisor being sane. */
                    vg_tel_begin(tel);
                    tel->cmd_reason     = VG_STOP_WATCHDOG;
                    tel->cmd_trigger_ns = trigger;
                    tel->cmd_stop_seq++;
                    vg_tel_end(tel);
                } else if (plant_fd >= 0) {
                    (void)devctl(plant_fd, DCMD_VG_STOP, &cmd, sizeof(cmd), NULL);
                }
                memset(&st, 0, sizeof(st));
                (void)st;
                trips++;
                if (trips <= 3) {
                    printf("WATCHDOG  supervisor silent past %d ms, actuator zeroed, trips=%llu\n",
                           VG_WATCHDOG_MS, (unsigned long long)trips);
                    fflush(stdout);
                }
            }
        } else {
            last_alive_ns = vg_now_ns();    /* the supervisor is alive */
            tripped = 0;                    /* re-arm */
        }
    }
    return 0;
}
