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
#include "vg_iso.h"

int main(int argc, char **argv)
{
    name_attach_t *attach;
    struct sched_param sp;
    int plant_fd = -1;
    int iso;
    uint64_t trips = 0;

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

    printf("watchdog: armed, %d ms silence trips it, partitions %s\n",
           VG_WATCHDOG_MS, iso > 0 ? "ON" : "OFF");
    fflush(stdout);

    for (;;) {
        struct _pulse pulse;
        uint64_t deadline = vg_now_ns() + (uint64_t)VG_WATCHDOG_MS * 1000000ull;
        int rcvid;

        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &deadline, NULL);
        rcvid = MsgReceive(attach->chid, &pulse, sizeof(pulse), NULL);

        if (rcvid == -1 && errno == ETIMEDOUT) {
            vg_actuator_cmd_t cmd;
            vg_plant_state_t  st;

            memset(&cmd, 0, sizeof(cmd));
            cmd.velocity   = 0.0;
            cmd.generation = VG_STOP_WATCHDOG;
            cmd.trigger_ns = deadline;

            devctl(plant_fd, DCMD_VG_STOP, &cmd, sizeof(cmd), NULL);
            memset(&st, 0, sizeof(st));
            if (devctl(plant_fd, DCMD_VG_GET_STATE, &st, sizeof(st), NULL) == EOK) {
                trips++;
                printf("WATCHDOG  supervisor silent past %d ms, actuator zeroed, latency=%.2f ms, trips=%llu\n",
                       VG_WATCHDOG_MS, st.last_stop_latency_ms, (unsigned long long)trips);
                fflush(stdout);
            }
        }
        /* a pulse means the supervisor is alive: nothing to do */
    }
    return 0;
}
