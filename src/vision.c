/*
 * vision.c - the adaptive side of the machine.
 *
 * A camera-and-planner stand-in: it reads where the machine is, decides
 * where it should be, and asks the safety loop for the velocity that gets it
 * there. It has no authority of its own; every command is a proposal.
 *
 * Fault modes for the demo:
 *   --rogue SECONDS   after SECONDS, ask for a velocity outside the envelope
 *   --stall SECONDS   after SECONDS, go quiet but stay alive (a hung planner)
 *   --target METRES   where to drive
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <math.h>
#include <fcntl.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <devctl.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_telemetry.h"
#include "vg_iso.h"

static double clamp(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

int main(int argc, char **argv)
{
    int    coid;
    int    plant_fd;
    double target = 2.0;
    double sweep_amp = 0.0;      /* metres; 0 keeps the old move-and-hold */
    double sweep_period = 9.0;
    double rogue_at = -1.0;
    double stall_at = -1.0;
    uint32_t session = 0;
    uint64_t t0;
    int    iso;
    double last_report = 0.0;
    double cmd = 0.0;
    vg_telemetry_t *tel = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--target") && i + 1 < argc)      target    = atof(argv[++i]);
        else if (!strcmp(argv[i], "--sweep") && i + 2 < argc)  { sweep_amp = atof(argv[++i]); sweep_period = atof(argv[++i]); }
        else if (!strcmp(argv[i], "--rogue") && i + 1 < argc)  rogue_at  = atof(argv[++i]);
        else if (!strcmp(argv[i], "--stall") && i + 1 < argc)  stall_at  = atof(argv[++i]);
    }

    iso = vg_apply_priority_env("VG_PRIORITY");

    for (coid = -1; coid < 0; ) {
        coid = name_open(VG_SUPERVISOR, 0);
        if (coid < 0)
            usleep(100000);
    }

    {
        vg_register_t       req;
        vg_register_reply_t rep;

        memset(&req, 0, sizeof(req));
        memset(&rep, 0, sizeof(rep));
        req.type  = VG_MSG_REGISTER;
        req.magic = VG_SESSION_TOKEN;
        req.role  = VG_ROLE_VISION;

        if (MsgSend(coid, &req, sizeof(req), &rep, sizeof(rep)) == -1 || rep.status != EOK) {
            fprintf(stderr, "vision: registration refused (%s)\n", strerror(rep.status ? rep.status : errno));
            return 1;
        }
        session = rep.session;
    }

    plant_fd = open(VG_PLANT_PATH, O_RDWR);
    if (plant_fd >= 0) {
        vg_register_devctl_t reg = { VG_ROLE_VISION, 0 };
        (void)devctl(plant_fd, DCMD_VG_REGISTER, &reg, sizeof(reg), NULL);
    }
    /* Where the machine actually is comes from the block the plant writes,
     * not from a reply whose offset this program got wrong once already. */
    tel = vg_telemetry_open(0, 100);

    printf("vision: registered, session %u, %s, partitions %s\n",
           session,
           sweep_amp > 0.0 ? "sweeping the rail" : "driving to a point",
           iso > 0 ? "ON" : "OFF");
    if (sweep_amp > 0.0)
        printf("vision: traverse +/-%.2f m every %.1f s\n", sweep_amp, sweep_period);
    if (rogue_at > 0) printf("vision: rogue command at t+%.1f s\n", rogue_at);
    if (stall_at > 0) printf("vision: will go quiet at t+%.1f s\n", stall_at);
    fflush(stdout);

    t0 = vg_now_ns();

    for (;;) {
        double   t = (double)(vg_now_ns() - t0) / 1e9;
        double   setpoint;
        vg_plant_state_t st;
        vg_proposal_t    prop;
        vg_proposal_reply_t rep;
        vg_heartbeat_t   hb;

        if (stall_at > 0 && t >= stall_at) {
            /* alive, scheduled, and useless: exactly what a hung planner
             * looks like from the outside */
            sleep(1);
            continue;
        }

        memset(&st, 0, sizeof(st));
        if (tel)
            st.position = tel->position;

        /* A machine at work does not park. The setpoint travels, so the
         * joints are always in motion and a stop always lands mid-stroke -
         * which is the only way the stop means anything. */
        setpoint = target;
        if (sweep_amp > 0.0)
            setpoint = sweep_amp * sin(2.0 * 3.14159265358979323846 * t / sweep_period);

        cmd = clamp(0.8 * (setpoint - st.position), -0.8, 0.8);

        if (rogue_at > 0 && t >= rogue_at) {
            cmd = 3.0;                      /* outside the 1.0 m/s envelope */
            rogue_at = -1.0;
        }

        memset(&prop, 0, sizeof(prop));
        prop.type     = VG_MSG_PROPOSAL;
        prop.session  = session;
        prop.velocity = cmd;
        prop.stamp_ns = vg_now_ns();

        memset(&rep, 0, sizeof(rep));
        if (MsgSend(coid, &prop, sizeof(prop), &rep, sizeof(rep)) == -1) {
            fprintf(stderr, "vision: supervisor gone (%s), exiting\n", strerror(errno));
            return 2;
        }

        memset(&hb, 0, sizeof(hb));
        hb.type     = VG_MSG_HEARTBEAT;
        hb.session  = session;
        hb.stamp_ns = vg_now_ns();
        MsgSend(coid, &hb, sizeof(hb), &hb, sizeof(hb));

        if (t - last_report >= 1.0) {
            printf("vision: t=%5.1fs set=%6.3f m position=%6.3f m asking=%5.3f m/s %s\n",
                   t, setpoint, st.position, cmd, rep.accepted ? "accepted" : "REFUSED");
            fflush(stdout);
            last_report = t;
        }

        usleep(VG_HEARTBEAT_MS * 1000);
    }
    return 0;
}
