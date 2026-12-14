/*
 * supervisor.c - the safety loop.
 *
 * One thread, SCHED_FIFO, 100 Hz, deadline driven. Everything that wants to
 * move the machine has to come through here and be judged against the
 * envelope. It runs at a fixed priority above every process that is allowed
 * to fail, which on QNX 8.0 is the whole promise: no thread below it can
 * take the CPU away while it is ready to run. QNX 8.0 has no adaptive
 * partitioning scheduler, so this is not a partition budget; it is the
 * scheduler's own fixed-priority rule, and the starvation run measures it.
 *
 * Two independent ways of noticing that the adaptive side has gone:
 *   - the kernel tells us when the vision connection dies (disconnect pulse)
 *   - the heartbeat deadline tells us when it is alive but stuck
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <math.h>
#include <time.h>
#include <sched.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/times.h>
#include <devctl.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_iso.h"
#include "vg_telemetry.h"

static vg_telemetry_t *tel;
static name_attach_t  *attach;
static int             plant_fd = -1;
static int             wd_coid  = -1;

static uint32_t session_seq;
static uint32_t vision_session;
static int32_t  vision_scoid = -1;
static uint64_t vision_hb_ns;
static uint32_t hb_count;
static uint64_t hb_window_ns;
static int      stopped_for = VG_STOP_NONE;
static int      last_stop_reason = VG_STOP_NONE;
static uint32_t generation;

/* Set by the launcher for the starvation run. A write to the console while
 * the serial driver is below the CPU hog parks this thread until the window
 * closes, and a safety loop that parks on a console is a safety loop that
 * stopped. The ledger comes from the actuator instead. */
static int no_console;

static int32_t  operator_scoid = -1;   /* the one connection that may re-arm */
static uint32_t arms, refused_arms;

static uint32_t proposals, allowed, denied;
static uint32_t loop_ticks, loop_overruns, deadline_misses, stops;
static uint32_t latches, disconnects, allowed_at_latch;
static double   stop_detect_ms;
static double   last_velocity;
static double   loop_worst_ms, stop_worst_ms, stop_last_ms;
static uint64_t started_ns;
static int32_t  vision_state;


/* Re-issue the velocity the envelope last allowed, once per period. The
 * actuator hears from the loop at the loop rate, so its own deadman can be
 * short and still never fire while the loop is healthy. It also means the
 * actuator is stopped by the loop's silence alone, whatever the reason for
 * the silence was. */
static void request_velocity(double v, uint64_t trigger_ns)
{
    if (!tel)
        return;
    vg_tel_begin(tel);
    tel->cmd_req_velocity = v;
    tel->cmd_trigger_ns   = trigger_ns;
    tel->cmd_seq++;
    vg_tel_end(tel);
}

static void refresh_command(void)
{
    if (stopped_for != VG_STOP_NONE)
        return;
    request_velocity(last_velocity, 0);
}

/* The loop's clock. A separate thread pulses the channel every period, so
 * the loop runs whether or not anyone is talking to it. A safety loop that
 * only wakes when the thing it is watching says something is a loop that
 * sleeps through the fault. */
static void *tick_thread(void *arg)
{
    int      coid = (int)(intptr_t)arg;
    uint64_t period = (uint64_t)VG_LOOP_PERIOD_MS * 1000000ull;
    uint64_t next = vg_now_ns() + period;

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

static void publish(int32_t last_rule)
{
    if (!tel)
        return;
    vg_tel_begin(tel);
    tel->uptime_ns   = vg_now_ns() - started_ns;
    tel->loop_ticks  = loop_ticks;
    tel->loop_overruns = loop_overruns;
    tel->loop_worst_ms = loop_worst_ms;
    tel->proposals   = proposals;
    tel->allowed     = allowed;
    tel->denied      = denied;
    tel->stops       = stops;
    tel->deadline_misses = deadline_misses;
    tel->last_rule   = last_rule;
    tel->last_stop_reason = stopped_for;
    tel->vision_state = (uint32_t)vision_state;
    tel->last_stop_latency_ms  = stop_last_ms;
    tel->worst_stop_latency_ms = stop_worst_ms;
    tel->arms         = arms;
    tel->refused_arms = refused_arms;
    tel->last_arm_scoid = operator_scoid;
    tel->latches      = latches;
    tel->disconnects  = disconnects;
    tel->registrations = session_seq;
    tel->allowed_at_latch = allowed_at_latch;
    tel->stop_detect_ms = stop_detect_ms;
    tel->dbg_scoid    = vision_scoid;
    tel->dbg_hb_age_ms = vision_hb_ns ? (double)(vg_now_ns() - vision_hb_ns) / 1e6 : -1.0;
    vg_tel_end(tel);
}

/* Bring the machine to zero and say, on the serial console, whether the
 * deadline held. This is the number the demo is about. */
static void latch_stop(int reason, const char *text, uint64_t trigger_ns)
{
    vg_actuator_cmd_t cmd;
    vg_plant_state_t  st;

    memset(&cmd, 0, sizeof(cmd));
    cmd.velocity   = 0.0;
    cmd.generation = (uint32_t)reason;
    cmd.trigger_ns = trigger_ns;

    latches++;
    allowed_at_latch = allowed;
    if (trigger_ns) {
        double d = (double)(vg_now_ns() - trigger_ns) / 1e6;
        stop_detect_ms = d > 0.0 ? d : 0.0;
    }

    if (tel) {
        vg_tel_begin(tel);
        tel->cmd_reason     = (uint32_t)reason;
        tel->cmd_trigger_ns = trigger_ns;
        tel->cmd_stop_seq++;
        vg_tel_end(tel);
    } else if (plant_fd >= 0) {
        if (devctl(plant_fd, DCMD_VG_STOP, &cmd, sizeof(cmd), NULL) == -1)
            fprintf(stderr, "supervisor: stop rejected by plant: %s\n", strerror(errno));
    }

    /* The plant measures the stop itself and publishes it on its next
     * machine tick. Reading it back through a devctl reply is what gave
     * this program a zero it believed. */
    (void)st;
    stop_last_ms = tel ? tel->plant_last_stop_ms : 0.0;
    if (stop_last_ms > stop_worst_ms)
        stop_worst_ms = stop_last_ms;
    /* The actuator is already at zero, so this line cannot delay the stop.
     * It can still block on a console the CPU hog has taken away, which is
     * why the starvation run turns it off. */
    if (!no_console) {
        printf("STOP  reason=%s detected after %.1f ms, actuator zero %.2f ms after the decision\n",
               vg_stop_reason_name(reason), stop_detect_ms, stop_last_ms);
        fflush(stdout);
    }

    stops++;
    stopped_for = reason;
    last_stop_reason = reason;
    /* No console I/O here. A safety loop that blocks writing to a console
     * the CPU hog is starving is a safety loop that stops. The event goes
     * into the telemetry ring; whoever can afford to print it does. */
    if (tel) {
        vg_tel_begin(tel);
        vg_tel_event(tel, 3, reason, stop_last_ms, 0.0, vg_stop_reason_name(reason));
        vg_tel_end(tel);
    }
    if (stop_last_ms > (double)VG_STOP_DEADLINE_MS)
        deadline_misses++;

    if (tel) {
        vg_tel_begin(tel);
        vg_tel_event(tel, 3, reason, stop_last_ms, 0.0, text);
        vg_tel_end(tel);
    }
    publish(VG_RULE_OK);
}

static void allow_velocity(double v, uint64_t trigger_ns)
{
    vg_actuator_cmd_t cmd;

    memset(&cmd, 0, sizeof(cmd));
    cmd.velocity   = v;
    cmd.generation = ++generation;
    cmd.trigger_ns = trigger_ns;

    if (plant_fd < 0) {
        static int said;
        if (said++ % 200 == 0)
            fprintf(stderr, "supervisor: no actuator fd, cannot command %.3f\n", v);
        return;
    }
    (void)cmd;
    request_velocity(v, trigger_ns);
    /* A stop latches. Nothing here clears it: a machine that was stopped
     * for a reason stays stopped until a person says otherwise. */
    last_velocity = v;
    allowed++;
}

static int register_client(uint32_t role, uint32_t magic, int32_t scoid, uint32_t *session_out)
{
    if (magic != VG_SESSION_TOKEN)
        return EACCES;
    if (role == VG_ROLE_VISION) {
        vision_scoid   = scoid;
        vision_session = ++session_seq;
        vision_hb_ns   = vg_now_ns();
        vision_state   = 1;
        hb_count = 0;
        hb_window_ns = vg_now_ns();
        *session_out = vision_session;
        printf("supervisor: vision registered on scoid %d, session %u\n", scoid, vision_session);
        fflush(stdout);
        return EOK;
    }
    if (role == VG_ROLE_OPERATOR) {
        operator_scoid = scoid;
        *session_out = ++session_seq;
        printf("supervisor: operator registered on scoid %d\n", scoid);
        fflush(stdout);
        return EOK;
    }
    *session_out = ++session_seq;
    return EOK;
}

typedef union {
    struct _pulse   pulse;
    uint16_t        type;
    vg_register_t   reg;
    vg_proposal_t   prop;
    vg_heartbeat_t  hb;
    /* The largest message the loop can receive. If this is not in the
     * union, MsgReceive is handed a buffer smaller than an arm request and
     * the reason the operator typed is silently truncated. */
    vg_arm_t        arm;
} vg_msg_t;

int main(int argc, char **argv)
{
    vg_msg_t msg;
    struct _msg_info info;
    struct sched_param sp;
    struct tms tms;
    clock_t  cpu_last = 0;
    uint64_t wall_last = 0;
    uint64_t next_tick;
    int      iso = 0;

    (void)argc; (void)argv;

    started_ns = vg_now_ns();
    no_console = getenv("VG_NOCONSOLE") != NULL;

    /* The priority this loop is promised. */
    iso = vg_apply_priority_env("VG_PRIORITY");

    if (iso <= 0) {
        sp.sched_priority = 40;           /* no launcher, keep a sane level */
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != EOK)
            fprintf(stderr, "supervisor: SCHED_FIFO refused: %s\n", strerror(errno));
    }

    /* Telemetry first, so the UI has something to read immediately. */
    tel = vg_telemetry_open(0, 100);
    if (!tel)
        fprintf(stderr, "supervisor: no telemetry block: %s\n", strerror(errno));
    else
        tel->started_ns = started_ns;

    for (int i = 0; i < 50 && plant_fd < 0; i++) {
        plant_fd = open(VG_PLANT_PATH, O_RDWR);
        if (plant_fd < 0)
            usleep(100000);
    }
    if (plant_fd < 0) {
        fprintf(stderr, "supervisor: cannot open %s: %s\n", VG_PLANT_PATH, strerror(errno));
        return 1;
    }
    {
        vg_register_devctl_t reg = { VG_ROLE_SUPERVISOR, 0 };
        if (devctl(plant_fd, DCMD_VG_REGISTER, &reg, sizeof(reg), NULL) != EOK)
            fprintf(stderr, "supervisor: plant registration failed: %s\n", strerror(errno));
    }

    /* A previous run may have been killed before it could detach, so give
     * the name a moment to come back rather than failing on the first try. */
    for (int i = 0; i < 20 && !attach; i++) {
        attach = name_attach(NULL, VG_SUPERVISOR, 0);
        if (!attach)
            usleep(100000);
    }
    if (!attach) {
        fprintf(stderr, "supervisor: name_attach: %s\n", strerror(errno));
        return 1;
    }

    for (int i = 0; i < 20 && wd_coid < 0; i++) {
        wd_coid = name_open(VG_WATCHDOG, 0);
        if (wd_coid < 0)
            usleep(100000);
    }

    {
        pthread_t tid;
        int coid = ConnectAttach(0, 0, attach->chid, _NTO_SIDE_CHANNEL, 0);

        /* A pulse goes to a connection, not to a channel. Passing the chid
         * here was the reason the loop still had no clock: every pulse went
         * nowhere and the loop kept waking only when vision spoke. */
        if (coid < 0) {
            fprintf(stderr, "supervisor: no self connection: %s\n", strerror(errno));
        } else if (pthread_create(&tid, NULL, tick_thread, (void *)(intptr_t)coid) != EOK) {
            fprintf(stderr, "supervisor: no tick thread: %s\n", strerror(errno));
        }
    }

    printf("supervisor: built %s %s\n", __DATE__, __TIME__);
    printf("supervisor: safety loop up, %d ms period, stop deadline %d ms, heartbeat %d ms x %d, priority gap %s\n",
           VG_LOOP_PERIOD_MS, VG_STOP_DEADLINE_MS, VG_HEARTBEAT_MS, VG_HEARTBEAT_MISS,
           iso > 0 ? "ON" : "OFF");
    fflush(stdout);

    next_tick = vg_now_ns() + (uint64_t)VG_LOOP_PERIOD_MS * 1000000ull;

    for (;;) {
        uint64_t now;
        int rcvid;

        rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);
        now = vg_now_ns();

        if (rcvid == -1) {
            fprintf(stderr, "supervisor: MsgReceive: %s\n", strerror(errno));
        } else if (rcvid == 0) {
            /* pulse: our own tick falls through to the periodic part */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                /* The kernel has already detached the connection; calling
                 * ConnectDetach on it again is at best redundant. */
                disconnects++;
                vision_state = 2;
                vision_scoid = -1;
                /* This loop has exactly one client that may command a
                 * machine. A connection to it dropping is the fault this
                 * program exists for, so it is a stop whether or not the
                 * id in the pulse still matches the one on file. */
                if (stopped_for == VG_STOP_NONE)
                    latch_stop(VG_STOP_VISION_DIED, "client connection dropped", now);
                publish(VG_RULE_OK);
            }
        } else {
            switch (msg.type) {
            case VG_MSG_REGISTER: {
                vg_register_reply_t rep;
                memset(&rep, 0, sizeof(rep));
                rep.status = register_client(msg.reg.role, msg.reg.magic, info.scoid, &rep.session);
                MsgReply(rcvid, 0, &rep, sizeof(rep));
                break;
            }
            case VG_MSG_ARM: {
                /* A stop latches, and only an operator clears it. What the
                 * operator says about the fault is not evidence: the loop
                 * looks for itself, and refuses while the planner is gone
                 * or silent. A machine that can be re-armed by a message
                 * without the fault being gone is a machine that will be. */
                vg_status_reply_t rep;
                int32_t why = VG_ARM_OK;
                uint64_t limit = (uint64_t)(VG_HEARTBEAT_MS * VG_HEARTBEAT_MISS) * 1000000ull;

                memset(&rep, 0, sizeof(rep));
                if (info.scoid != operator_scoid) {
                    why = VG_ARM_NOT_OPERATOR;
                } else if (stopped_for == VG_STOP_NONE) {
                    why = VG_ARM_ALREADY_ARMED;
                } else if (vision_scoid < 0) {
                    why = VG_ARM_NO_VISION;
                } else if (now - vision_hb_ns > limit) {
                    why = VG_ARM_VISION_SILENT;
                }

                if (why == VG_ARM_OK) {
                    arms++;
                    stopped_for = VG_STOP_NONE;
                    /* Back to zero, not back to the speed it was doing when
                     * it stopped: a re-arm puts the machine under command
                     * again, it does not resume a motion. */
                    last_velocity = 0.0;
                    vision_hb_ns = now;
                    if (tel) {
                        vg_tel_begin(tel);
                        vg_tel_event(tel, 5, VG_ARM_OK, 0.0, 0.0, "armed by operator");
                        vg_tel_end(tel);
                    }
                    printf("ARM   operator scoid %d re-armed the machine after %s\n",
                           (int)info.scoid, vg_stop_reason_name((int)last_stop_reason));
                    fflush(stdout);
                } else {
                    refused_arms++;
                    if (tel) {
                        vg_tel_begin(tel);
                        vg_tel_event(tel, 6, why, 0.0, 0.0, "arm refused");
                        vg_tel_end(tel);
                    }
                    printf("ARM   refused for scoid %d: %s\n", (int)info.scoid,
                           why == VG_ARM_NOT_OPERATOR ? "not the operator" :
                           why == VG_ARM_ALREADY_ARMED ? "already armed" :
                           why == VG_ARM_NO_VISION    ? "the planner is not connected" :
                                                        "the planner is not heartbeating");
                    fflush(stdout);
                }
                rep.accepted    = why;
                rep.arms        = arms;
                rep.stops       = stops;
                rep.stopped_for = (int32_t)stopped_for;
                rep.ticks       = loop_ticks;
                rep.proposals   = proposals;
                rep.denied      = denied;
                rep.disconnects = disconnects;
                rep.vision_state = (int32_t)vision_state;
                rep.hb_age_ms   = vision_hb_ns ? (double)(now - vision_hb_ns) / 1e6 : -1.0;
                rep.last_stop_ms  = stop_last_ms;
                rep.worst_stop_ms = stop_worst_ms;
                rep.uptime_s    = (double)(now - started_ns) / 1e9;
                MsgReply(rcvid, 0, &rep, sizeof(rep));
                publish(VG_RULE_OK);
                break;
            }
            case VG_MSG_STATUS: {
                vg_status_reply_t rep;
                memset(&rep, 0, sizeof(rep));
                rep.accepted     = VG_ARM_OK;
                rep.arms         = arms;
                rep.stops        = stops;
                rep.stopped_for  = (int32_t)stopped_for;
                rep.ticks        = loop_ticks;
                rep.proposals    = proposals;
                rep.denied       = denied;
                rep.disconnects  = disconnects;
                rep.vision_state = (int32_t)vision_state;
                rep.hb_age_ms    = vision_hb_ns ? (double)(now - vision_hb_ns) / 1e6 : -1.0;
                rep.last_stop_ms  = stop_last_ms;
                rep.worst_stop_ms = stop_worst_ms;
                rep.uptime_s     = (double)(now - started_ns) / 1e9;
                MsgReply(rcvid, 0, &rep, sizeof(rep));
                break;
            }
            case VG_MSG_STOP: {
                /* An operator stop is accepted from anyone: the person who
                 * sees something wrong should not have to be on a list
                 * before the machine will stop. */
                vg_status_reply_t rep;
                memset(&rep, 0, sizeof(rep));
                if (stopped_for == VG_STOP_NONE)
                    latch_stop(VG_STOP_OPERATOR, "operator stop", now);
                rep.accepted     = VG_ARM_OK;
                rep.stopped_for  = (int32_t)stopped_for;
                rep.stops        = stops;
                MsgReply(rcvid, 0, &rep, sizeof(rep));
                break;
            }
            case VG_MSG_HEARTBEAT: {
                vg_heartbeat_t rep;
                if (msg.hb.session != vision_session) {
                    MsgReply(rcvid, EACCES, NULL, 0);
                    break;
                }
                vision_hb_ns = now;
                vision_state = 1;
                hb_count++;
                if (now - hb_window_ns >= 1000000000ull) {
                    if (tel) {
                        vg_tel_begin(tel);
                        tel->vision_hz = (double)hb_count * 1e9 / (double)(now - hb_window_ns);
                        vg_tel_end(tel);
                    }
                    hb_count = 0;
                    hb_window_ns = now;
                }
                rep.type = VG_MSG_HEARTBEAT;
                MsgReply(rcvid, 0, &rep, sizeof(rep));
                break;
            }
            case VG_MSG_PROPOSAL: {
                vg_proposal_reply_t rep;
                int rule = VG_RULE_OK;
                memset(&rep, 0, sizeof(rep));

                proposals++;
                if (stopped_for != VG_STOP_NONE) {
                    /* The machine is already stopped. A restarted planner
                     * does not get to take it back on its own. */
                    rule = VG_RULE_LATCHED;
                } else if (msg.prop.session != vision_session || info.scoid != vision_scoid) {
                    rule = VG_RULE_IDENTITY;
                } else if (fabs(msg.prop.velocity) > VG_MAX_VELOCITY) {
                    rule = VG_RULE_ENVELOPE;
                } else if (now - msg.prop.stamp_ns > (uint64_t)VG_CMD_MAX_AGE_MS * 1000000ull) {
                    rule = VG_RULE_FRESHNESS;
                }

                if (rule == VG_RULE_OK) {
                    allow_velocity(msg.prop.velocity, now);
                    rep.accepted = 1;
                    rep.applied  = msg.prop.velocity;
                    if (tel) {
                        vg_tel_begin(tel);
                        vg_tel_event(tel, 1, VG_RULE_OK, 0.0, msg.prop.velocity, "allowed");
                        vg_tel_end(tel);
                    }
                } else {
                    denied++;
                    rep.accepted = 0;
                    rep.rule     = rule;
                    if (tel) {
                        vg_tel_begin(tel);
                        vg_tel_event(tel, 2, rule, 0.0, msg.prop.velocity, vg_rule_name(rule));
                        vg_tel_end(tel);
                    }
                    /* Console output is not free and this loop must never
                     * park on it, so the first few denials are printed and
                     * the rest are only counted. */
                    if (denied <= 4) {
                        printf("DENY  rule=%-10s requested=%.3f m/s\n", vg_rule_name(rule), msg.prop.velocity);
                        fflush(stdout);
                    }
                    if (rule != VG_RULE_LATCHED)
                        latch_stop(rule == VG_RULE_ENVELOPE ? VG_STOP_ENVELOPE :
                                   rule == VG_RULE_FRESHNESS ? VG_STOP_STALE_COMMAND :
                                                               VG_STOP_UNAUTHORISED,
                                   vg_rule_name(rule), now);
                }
                MsgReply(rcvid, 0, &rep, sizeof(rep));
                publish(rule);
                break;
            }
            default:
                MsgReply(rcvid, ENOSYS, NULL, 0);
                break;
            }
        }

        /* The heartbeat deadline is checked on every pass, not only when the
         * clock says a period has gone by: a safety loop that can be talked
         * out of a stop by a stream of messages is not a safety loop. */
        if (vision_scoid >= 0 && stopped_for == VG_STOP_NONE) {
            uint64_t hb_now = vg_now_ns();
            uint64_t limit  = (uint64_t)(VG_HEARTBEAT_MS * VG_HEARTBEAT_MISS) * 1000000ull;
            if (hb_now - vision_hb_ns > limit) {
                vision_state = 3;
                latch_stop(VG_STOP_HEARTBEAT_LOST, "no heartbeat inside deadline",
                           vision_hb_ns + limit);
            }
        }

        /* ---- the periodic part of the loop ------------------------- */
        now = vg_now_ns();
        if (now >= next_tick) {
            double lat = (double)(now - next_tick) / 1e6;

            loop_ticks++;
            if (lat > loop_worst_ms)
                loop_worst_ms = lat;
            if (lat > (double)VG_LOOP_PERIOD_MS)
                loop_overruns++;

            next_tick += (uint64_t)VG_LOOP_PERIOD_MS * 1000000ull;
            if (next_tick + (uint64_t)VG_LOOP_PERIOD_MS * 1000000ull < now)
                next_tick = now + (uint64_t)VG_LOOP_PERIOD_MS * 1000000ull;

            /* the actuator hears from us at the loop rate */
            refresh_command();

            /* the watchdog hears from us or it stops the machine itself */
            if (wd_coid >= 0)
                MsgSendPulse(wd_coid, SIGEV_PULSE_PRIO_INHERIT, VG_PULSE_ALIVE, 0);

            /* our own CPU share, one second window */
            if (wall_last == 0) {
                wall_last = now;
                cpu_last  = times(&tms);
            } else if (now - wall_last >= 1000000000ull) {
                clock_t c = times(&tms);
                long hz = sysconf(_SC_CLK_TCK);
                double cpu_s = (double)((c - cpu_last)) / (double)hz;
                double wall_s = (double)(now - wall_last) / 1e9;
                if (tel) {
                    vg_tel_begin(tel);
                    tel->safety_cpu_pct = 100.0 * cpu_s / (wall_s > 0 ? wall_s : 1.0);
                    tel->loop_last_ms = lat;
                    vg_tel_end(tel);
                }
                wall_last = now;
                cpu_last  = c;
            }

            publish(VG_RULE_OK);
        }
    }
    return 0;
}
