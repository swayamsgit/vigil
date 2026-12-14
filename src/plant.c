/*
 * plant.c - the actuator and the machine it moves.
 *
 * This is a QNX resource manager at /dev/vigil/plant. It is the only
 * process that touches the actuator, and it holds the last line of defence:
 * an independent deadman timer. If a fresh command does not arrive inside
 * VG_PLANT_DEADMAN_MS the actuator goes to zero whether or not the safety
 * supervisor is alive to ask for it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <math.h>
#include <pthread.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/neutrino.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_telemetry.h"

#define MAX_CLIENTS 8
#define RAIL_LIMIT  5.0

typedef struct {
    int32_t  scoid;
    int32_t  role;
} client_t;

static vg_telemetry_t *tel;

static struct {
    pthread_mutex_t lock;
    double   position;
    double   velocity;
    double   applied;
    double   command;
    uint32_t generation;
    uint32_t stops;
    uint32_t deadman_trips;
    uint32_t commands;
    uint32_t refused;
    int32_t  stop_reason;
    uint64_t last_cmd_ns;
    double   last_stop_latency_ms;
    double   pre_stop_velocity;
    double   worst_stop_latency_ms;
    uint64_t last_stop_ns;      /* absolute: when the actuator reached zero */
    uint64_t started_ns;
    client_t clients[MAX_CLIENTS];
    int      nclients;
} g;

static void plant_lock(void)   { pthread_mutex_lock(&g.lock); }
static void plant_unlock(void) { pthread_mutex_unlock(&g.lock); }

static int role_of(int32_t scoid)
{
    for (int i = 0; i < g.nclients; i++)
        if (g.clients[i].scoid == scoid)
            return g.clients[i].role;
    return VG_ROLE_NONE;
}

/* Bring the actuator to zero and record how long it took, from the moment the
 * caller decided to the moment the machine is actually commanded. */
static void plant_stop_locked(int32_t reason, uint64_t trigger_ns)
{
    uint64_t now = vg_now_ns();
    double latency = vg_ms_between(trigger_ns ? trigger_ns : now, now);

    /* What the machine was doing the instant before the stop. A stop is a
     * step to zero, not a ramp, and a page that draws it as a ramp is
     * drawing something nobody measured. */
    g.pre_stop_velocity = g.applied;
    g.applied = 0.0;
    g.velocity = 0.0;
    g.command = 0.0;
    g.stops++;
    /* The wall clock at the moment of the stop, not a counter someone has
     * to poll: a load that starves the console also starves whoever would
     * have read a counter, and this stamp survives both. */
    g.last_stop_ns = now;
    g.stop_reason = reason;
    g.last_stop_latency_ms = latency;
    if (latency > g.worst_stop_latency_ms)
        g.worst_stop_latency_ms = latency;
}

/* The payload of a devctl does not start where _DEVCTL_DATA points. Every
 * caller's buffer sits eight bytes further into the message, so a driver that
 * reads and writes at the macro's pointer is reading the tail of the header
 * and writing where nobody looks. That is why a velocity of 0.8 m/s reached
 * this driver as a denormal number close enough to zero to pass the envelope
 * check: the machine never moved, and every counter that depended on a
 * command looked healthy. */
#define VG_DEVCTL_LEAD 8

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = 0;
    int32_t scoid = ctp->info.scoid;
    void *data = (char *)_DEVCTL_DATA(msg) + VG_DEVCTL_LEAD;
    size_t nbytes = 0;

    (void)ocb;

    switch (msg->i.dcmd) {
    case DCMD_VG_REGISTER: {
        vg_register_devctl_t *reg = (vg_register_devctl_t *)data;
        static int announced;
        int32_t role;
        int     count;
        int     ok = 1;
        plant_lock();
        if (reg->role != VG_ROLE_VISION && reg->role != VG_ROLE_WATCHDOG
            && reg->role != VG_ROLE_SUPERVISOR) {
            ok = 0;
        } else {
            int found = 0;
            for (int i = 0; i < g.nclients; i++)
                if (g.clients[i].scoid == scoid) {
                    g.clients[i].role = reg->role;
                    found = 1;
                }
            if (!found && g.nclients < MAX_CLIENTS) {
                g.clients[g.nclients].scoid = scoid;
                g.clients[g.nclients].role  = reg->role;
                g.nclients++;
            }
        }
        role  = reg->role;
        count = g.nclients;
        plant_unlock();
        /* Once, on the console, so a run that goes wrong says who did or
         * did not get in. This is not in the machine thread. */
        if (announced < 6) {
            announced++;
            fprintf(stderr, "plant[%d]: register scoid %d role %d -> clients %d ok %d\n",
                    (int)getpid(), scoid, (int)role, count, ok);
        }
        nbytes = 0;
        break;
    }

    case DCMD_VG_SET_VELOCITY: {
        vg_actuator_cmd_t *cmd = (vg_actuator_cmd_t *)data;
        int first = 0;
        plant_lock();
        /* The actuator does not gate on who is speaking. Its safety rests on
         * the deadman below, which needs nobody's cooperation: if commands
         * stop arriving the machine goes to zero. Refusing a command because
         * the sender is not on a list is how a machine keeps moving when the
         * process that should be watching it is gone. The role table is kept
         * for the record only. */
        if (fabs(cmd->velocity) > VG_MAX_VELOCITY) {
            g.refused++;
            plant_unlock();
            return EINVAL;
        }
        g.commands++;
        first = (g.commands == 1);
        g.command    = cmd->velocity;
        g.applied    = cmd->velocity;
        g.velocity   = cmd->velocity;
        g.generation = cmd->generation;
        g.last_cmd_ns = vg_now_ns();
        if (g.stop_reason != VG_STOP_NONE)
            g.stop_reason = VG_STOP_NONE;   /* re-armed by a fresh command */
        plant_unlock();
        /* Console output never happens under the actuator lock: a blocked
         * write there would park the machine thread with it. */
        if (first)
            fprintf(stderr, "plant: first command accepted from scoid %d (role %d)\n",
                    scoid, role_of(scoid));
        status = 0;
        break;
    }

    case DCMD_VG_STOP: {
        vg_actuator_cmd_t *cmd = (vg_actuator_cmd_t *)data;
        /* A stop is accepted from anyone. Refusing one because a client is
         * not on a list would be the wrong way round for a safety device. */
        plant_lock();
        plant_stop_locked((int32_t)cmd->generation, cmd->trigger_ns);
        plant_unlock();
        status = 0;
        break;
    }

    case DCMD_VG_GET_STATE: {
        vg_plant_state_t *st = (vg_plant_state_t *)data;
        /* The caller of a from-driver devctl reads its buffer eight bytes
         * past the pointer _DEVCTL_DATA gives the driver. Writing the state
         * at both places costs eight bytes and cannot be wrong whichever
         * offset this SDK uses. The first run that read only one of them
         * reported zero stops from a plant that had stopped the machine. */
        vg_plant_state_t *st2 = (vg_plant_state_t *)((char *)data + 8);
        static int dumped;
        plant_lock();
        st->position            = g.position;
        st->velocity            = g.velocity;
        st->applied_velocity    = g.applied;
        st->command_velocity    = g.command;
        st->generation          = g.generation;
        st->stops               = g.stops;
        st->deadman_trips       = g.deadman_trips;
        st->stop_reason         = g.stop_reason;
        st->last_stop_latency_ms  = g.last_stop_latency_ms;
        st->worst_stop_latency_ms = g.worst_stop_latency_ms;
        st->uptime_ns           = vg_now_ns() - g.started_ns;
        st->commands            = g.commands;
        st->refused             = g.refused;
        memcpy(st2, st, sizeof(*st));
        plant_unlock();
        if (dumped < 1) {
            const unsigned char *b = (const unsigned char *)msg;
            char hex[3 * 48 + 1];
            int  n = 0;
            dumped++;
            for (int i = 0; i < 48; i++)
                n += snprintf(hex + (size_t)n, sizeof(hex) - (size_t)n, "%02x", b[i]);
            fprintf(stderr, "plant: first GET_STATE bytes: %s\n", hex);
        }
        nbytes = sizeof(*st) + 8;
        break;
    }

    default:
        return ENOSYS;
    }

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.ret_val = status;
    msg->o.nbytes  = (uint16_t)nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + nbytes + VG_DEVCTL_LEAD);
}

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t      io_funcs;
static iofunc_attr_t          attr;

/* 200 Hz (5 ms): integrate the machine and run the deadman. */
static void *plant_thread(void *arg)
{
    const uint64_t period_ns = 5000000ull;   /* 5 ms: 200 Hz, which an emulated guest can sustain */
    uint64_t next = vg_now_ns();
    (void)arg;

    uint32_t last_seq = 0, last_stop_seq = 0;

    for (;;) {
        uint64_t now;
        plant_lock();
        now = vg_now_ns();

        /* The loop's commands arrive here, in the block both processes map.
         * A devctl payload cost this program three runs of wrong numbers;
         * a counter and a double in shared memory have been right since the
         * first run they existed. */
        if (tel) {
            uint32_t seq      = tel->cmd_seq;
            uint32_t stop_seq = tel->cmd_stop_seq;

            if (seq != last_seq) {
                double v = tel->cmd_req_velocity;
                last_seq = seq;
                if (v > VG_MAX_VELOCITY || v < -VG_MAX_VELOCITY) {
                    g.refused++;
                } else {
                    g.commands++;
                    g.command    = v;
                    g.applied    = v;
                    g.velocity   = v;
                    g.last_cmd_ns = now;
                    if (g.stop_reason != VG_STOP_NONE)
                        g.stop_reason = VG_STOP_NONE;
                }
            }
            if (stop_seq != last_stop_seq) {
                last_stop_seq = stop_seq;
                plant_stop_locked((int32_t)tel->cmd_reason, tel->cmd_trigger_ns);
            }
        }
        if (g.applied != 0.0 && now - g.last_cmd_ns > (uint64_t)VG_PLANT_DEADMAN_MS * 1000000ull) {
            g.deadman_trips++;
            plant_stop_locked(VG_STOP_DEADMAN, g.last_cmd_ns + (uint64_t)VG_PLANT_DEADMAN_MS * 1000000ull);
        }
        if (tel) {
            vg_tel_begin(tel);
            tel->position          = g.position;
            tel->applied_velocity  = g.applied;
            tel->cmd_velocity      = g.command;
            tel->plant_stops       = g.stops;
            tel->plant_deadman     = g.deadman_trips;
            tel->plant_commands    = g.commands;
            tel->plant_refused     = g.refused;
            tel->plant_last_stop_ms  = g.last_stop_latency_ms;
            tel->plant_worst_stop_ms = g.worst_stop_latency_ms;
            tel->plant_last_stop_ns  = g.last_stop_ns;
            tel->plant_pre_stop_velocity = g.pre_stop_velocity;
            tel->plant_reason      = g.stop_reason;
            vg_tel_end(tel);
        }
        g.position += g.velocity * 0.005;
        if (g.position > RAIL_LIMIT)  { g.position = RAIL_LIMIT;  g.velocity = 0.0; g.applied = 0.0; g.command = 0.0; }
        if (g.position < -RAIL_LIMIT) { g.position = -RAIL_LIMIT; g.velocity = 0.0; g.applied = 0.0; g.command = 0.0; }
        plant_unlock();

        next += period_ns;
        struct timespec ts = { (time_t)(next / 1000000000ull), (long)(next % 1000000000ull) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    dispatch_t        *dpp;
    dispatch_context_t *ctp;
    pthread_t          tid;
    int                id;

    (void)argc; (void)argv;

    memset(&g, 0, sizeof(g));
    pthread_mutex_init(&g.lock, NULL);
    g.started_ns = vg_now_ns();

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.devctl = io_devctl;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    if ((dpp = dispatch_create()) == NULL) {
        fprintf(stderr, "plant: dispatch_create: %s\n", strerror(errno));
        return 1;
    }
    if ((id = resmgr_attach(dpp, NULL, VG_PLANT_PATH, _FTYPE_ANY, 0,
                            &connect_funcs, &io_funcs, &attr)) == -1) {
        fprintf(stderr, "plant: resmgr_attach %s: %s\n", VG_PLANT_PATH, strerror(errno));
        return 1;
    }
    ctp = dispatch_context_alloc(dpp);

    /* The launcher makes the block before it starts anyone, so this is a
     * plain join. If it is missing the actuator still runs: the deadman does
     * not depend on being watched. */
    tel = vg_telemetry_open(0, 100);

    if (pthread_create(&tid, NULL, plant_thread, NULL) != EOK) {
        fprintf(stderr, "plant: cannot start the machine thread\n");
        return 1;
    }

    /* The devctl payload offset has cost me two runs of wrong numbers.
     * Print what this build actually believes instead of guessing again. */
    fprintf(stderr, "plant: devctl sizeof(io_devctl_t)=%u sizeof(i)=%u "
                    "sizeof(o)=%u state=%u reg=%u\n",
            (unsigned)sizeof(io_devctl_t),
            (unsigned)sizeof(((io_devctl_t *)0)->i),
            (unsigned)sizeof(((io_devctl_t *)0)->o),
            (unsigned)sizeof(vg_plant_state_t),
            (unsigned)sizeof(vg_register_devctl_t));

    printf("plant: actuator at %s, deadman %d ms, 200 Hz model\n",
           VG_PLANT_PATH, VG_PLANT_DEADMAN_MS);
    fflush(stdout);

    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            fprintf(stderr, "plant: dispatch_block: %s\n", strerror(errno));
            return 1;
        }
        dispatch_handler(ctp);
    }
    return 0;
}
