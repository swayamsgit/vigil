/*
 * Vigil - a QNX 8.0 safety loop that cannot be starved.
 *
 * The wire protocol, the safety envelope and the shared telemetry layout live
 * here so that every process agrees on the numbers.
 */
#ifndef VIGIL_H
#define VIGIL_H

#include <stdint.h>
#include <string.h>
#include <devctl.h>

/* ---- timing budget, milliseconds ---------------------------------- */
#define VG_LOOP_PERIOD_MS    10   /* safety supervisor period, 100 Hz      */
#define VG_STOP_DEADLINE_MS  20   /* trigger -> actuator at zero, worst    */
#define VG_HEARTBEAT_MS      50   /* vision heartbeat interval, 20 Hz      */
#define VG_HEARTBEAT_MISS    3    /* missed beats before the latch drops   */
#define VG_CMD_MAX_AGE_MS    100  /* a proposal older than this is stale   */
#define VG_PLANT_DEADMAN_MS  60   /* driver-side deadman, independent      */
#define VG_WATCHDOG_MS       40   /* supervisor silence before it acts     */
#define VG_HARSH_WINDOW_MS  12000 /* the load that never yields, bounded   */
#define VG_HARSH_THREADS     4    /* spinning threads above the loop       */

/* ---- safety envelope ---------------------------------------------- */
#define VG_MAX_VELOCITY      1.0  /* m/s, hard envelope on any command     */

/* ---- pulses ------------------------------------------------------- */
/* 1..127 are the codes an application may use. 1 is the supervisor's
 * "I am alive" pulse to the watchdog; 2 is the loop's own tick. */
#define VG_PULSE_ALIVE   1
#define VG_PULSE_TICK    2

/* ---- well known names --------------------------------------------- */
#define VG_PLANT_PATH    "/dev/vigil/plant"
#define VG_SUPERVISOR    "vigil_supervisor"
#define VG_WATCHDOG      "vigil_watchdog"
#define VG_SHM_NAME      "/vigil-telemetry"
#define VG_SESSION_TOKEN 0xB01A4D21u

/* ---- roles -------------------------------------------------------- */
enum vg_role {
    VG_ROLE_NONE       = 0,
    VG_ROLE_VISION     = 1,
    VG_ROLE_WATCHDOG   = 2,
    VG_ROLE_SUPERVISOR = 3,
    VG_ROLE_OPERATOR   = 4   /* the one role that may re-arm a stopped machine */
};

/* ---- stop reasons ------------------------------------------------- */
enum vg_stop_reason {
    VG_STOP_NONE = 0,
    VG_STOP_VISION_DIED,
    VG_STOP_HEARTBEAT_LOST,
    VG_STOP_ENVELOPE,
    VG_STOP_STALE_COMMAND,
    VG_STOP_UNAUTHORISED,
    VG_STOP_DEADMAN,
    VG_STOP_WATCHDOG,
    VG_STOP_OPERATOR
};

const char *vg_stop_reason_name(int r);

/* ---- rules -------------------------------------------------------- */
enum vg_rule {
    VG_RULE_OK = 0,
    VG_RULE_IDENTITY,
    VG_RULE_ENVELOPE,
    VG_RULE_FRESHNESS,
    VG_RULE_HEARTBEAT,
    VG_RULE_LATCHED
};

const char *vg_rule_name(int r);

/* ---- messages, supervisor <-> vision / watchdog / operator -------- */
enum {
    VG_MSG_REGISTER  = 1,
    VG_MSG_PROPOSAL  = 2,
    VG_MSG_HEARTBEAT = 3,
    VG_MSG_ARM       = 4,   /* operator: clear a latch, once the fault is gone */
    VG_MSG_STATUS    = 5,   /* anyone: what the loop thinks right now          */
    VG_MSG_STOP      = 6    /* operator: stop the machine now                  */
};

/* Why an arm was refused. The loop checks the fault itself; a caller saying
 * it has been cleared is not evidence that it has. */
enum vg_arm_result {
    VG_ARM_OK = 0,
    VG_ARM_NOT_OPERATOR,
    VG_ARM_ALREADY_ARMED,
    VG_ARM_NO_VISION,
    VG_ARM_VISION_SILENT
};

typedef struct {
    uint16_t type;
    uint16_t pad;
    uint32_t magic;
    uint32_t role;
    uint32_t session;
} vg_register_t;

typedef struct {
    int32_t  status;
    uint32_t session;
} vg_register_reply_t;

typedef struct {
    uint16_t type;
    uint16_t pad;
    uint32_t session;
    double   velocity;
    uint64_t stamp_ns;
} vg_proposal_t;

typedef struct {
    uint16_t type;
    uint16_t pad;
    uint32_t session;
    uint64_t stamp_ns;
} vg_heartbeat_t;

typedef struct {
    int32_t  accepted;
    int32_t  rule;
    double   applied;
} vg_proposal_reply_t;

typedef struct {
    uint16_t type;
    uint16_t pad;
    uint32_t magic;
    uint32_t session;
    char     why[64];        /* who is asking and why, for the audit  */
} vg_arm_t;

typedef struct {
    int32_t  accepted;       /* vg_arm_result                         */
    uint32_t arms;           /* how many times this machine has been re-armed */
    uint32_t stops;
    int32_t  stopped_for;    /* vg_stop_reason, or VG_STOP_NONE       */
    uint32_t ticks;
    uint32_t proposals;
    uint32_t denied;
    uint32_t disconnects;
    int32_t  vision_state;
    double   hb_age_ms;
    double   last_stop_ms;
    double   worst_stop_ms;
    double   uptime_s;
} vg_status_reply_t;

/* ---- devctl interface on the plant -------------------------------- */
typedef struct {
    double   velocity;
    uint32_t generation;
    uint32_t flags;
    uint64_t trigger_ns;   /* when the supervisor decided: for latency  */
} vg_actuator_cmd_t;

typedef struct {
    double   position;
    double   velocity;
    double   applied_velocity;
    double   command_velocity;
    uint32_t generation;
    uint32_t stops;
    uint32_t deadman_trips;
    int32_t  stop_reason;
    double   last_stop_latency_ms;
    double   worst_stop_latency_ms;
    uint64_t uptime_ns;
    uint32_t commands;          /* velocity commands the plant accepted   */
    uint32_t refused;           /* commands the plant threw out           */
} vg_plant_state_t;

typedef struct {
    int32_t role;
    int32_t status;
} vg_register_devctl_t;

/* Registration is input only. The actuator does not gate commands on it, so
 * there is nothing to send back, and a devctl that asks for a reply on a
 * driver that has none is one more thing that can be silently wrong. */
#define DCMD_VG_REGISTER     __DIOT(_DCMD_MISC, 4, vg_register_devctl_t)

#define DCMD_VG_SET_VELOCITY __DIOT(_DCMD_MISC, 1, vg_actuator_cmd_t)
#define DCMD_VG_GET_STATE    __DIOF(_DCMD_MISC, 2, vg_plant_state_t)
#define DCMD_VG_STOP         __DIOT(_DCMD_MISC, 3, vg_actuator_cmd_t)

/* Reading the actuator.
 *
 * A from-driver devctl carries the caller's buffer eight bytes further into
 * the message than the pointer the driver is handed, so a driver that
 * replies where _DEVCTL_DATA points leaves the caller reading one field
 * late. That is exactly what happened: the first run read the plant's
 * velocity where it asked for its position, and read zero stops from a plant
 * that had stopped the machine. The driver replies eight bytes in and the
 * caller asks for eight bytes more than it needs, so the state lands
 * correctly whichever way the offset falls. */
typedef struct {
    vg_plant_state_t st;
    char             pad[8];
} vg_plant_read_t;

static inline int vg_plant_state(int fd, vg_plant_state_t *out)
{
    vg_plant_read_t r;

    if (fd < 0)
        return -1;
    memset(&r, 0, sizeof(r));
    if (devctl(fd, DCMD_VG_GET_STATE, &r, sizeof(r), NULL) == -1)
        return -1;
    *out = r.st;
    return 0;
}

/* ---- shared telemetry --------------------------------------------- */
#define VG_EVENT_RING 48
#define VG_TEXT      32

typedef struct {
    uint64_t ts_ns;
    int32_t  kind;        /* 1 allow, 2 deny, 3 stop, 4 deadline miss  */
    int32_t  reason;      /* vg_rule or vg_stop_reason                 */
    double   latency_ms;
    double   velocity;
    char     text[VG_TEXT];
} vg_event_t;

typedef struct {
    uint32_t seq;             /* seqlock: odd while being written       */
    uint32_t pad;

    uint64_t started_ns;
    uint64_t uptime_ns;

    /* safety loop */
    uint32_t loop_ticks;
    uint32_t loop_overruns;
    double   loop_worst_ms;
    double   loop_last_ms;
    double   safety_cpu_pct;   /* share of one core used by the loop    */

    /* decisions */
    uint32_t proposals;
    uint32_t allowed;
    uint32_t denied;
    uint32_t stops;
    uint32_t deadline_misses;
    int32_t  last_rule;
    int32_t  last_stop_reason;

    /* the actuator, mirrored from the plant */
    double   cmd_velocity;
    double   applied_velocity;
    double   position;

    /* the adaptive side */
    uint32_t vision_state;    /* 0 absent, 1 alive, 2 dead, 3 stalled  */
    double   vision_hz;
    double   hog_cpu_pct;

    /* stop latency, the number the whole demo is about */
    double   last_stop_latency_ms;
    double   worst_stop_latency_ms;
    double   stop_detect_ms;   /* fault -> the loop decided to stop      */

    /* the operator's hand on the machine: a latch is not a restart, and a
     * restart is not silent */
    uint32_t arms;
    uint32_t refused_arms;
    int32_t  last_arm_scoid;

    /* how the stop was reached: every path is counted, not assumed */
    uint32_t latches;
    uint32_t disconnects;
    uint32_t registrations;
    uint32_t allowed_at_latch;

    /* the command channel: the loop writes here, the plant applies it.
     * Two counters and a velocity, in the one place both processes already
     * agree on. The devctl path is kept for the device's own selftest. */
    uint32_t cmd_seq;          /* bumped for every new velocity request  */
    uint32_t cmd_stop_seq;     /* bumped for every stop                  */
    uint32_t cmd_reason;
    double   cmd_req_velocity;
    uint64_t cmd_trigger_ns;

    /* the actuator, published by the plant itself */
    uint32_t plant_stops;
    uint32_t plant_deadman;
    uint32_t plant_commands;
    uint32_t plant_refused;
    double   plant_last_stop_ms;
    double   plant_worst_stop_ms;
    int32_t  plant_reason;
    uint64_t plant_last_stop_ns;   /* when the actuator actually reached zero */
    double   plant_pre_stop_velocity; /* what it was doing the instant before */

    /* the starvation window: a load that never yields, bounded in time so
     * the machine can still report what happened while it was closed */
    uint32_t hog_threads;      /* asked for                             */
    uint32_t hog_running;      /* actually spinning, counted by them    */
    uint64_t hog_start_ns;
    uint64_t hog_end_ns;
    uint32_t ticks_in_window;
    uint32_t ticks_expected;
    uint32_t stops_in_window;
    double   hog_end_velocity;  /* what the actuator was doing when it closed */

    /* priority isolation, as the launcher set it up */
    int32_t  iso_active;
    int32_t  iso_safety_prio;
    int32_t  iso_adaptive_prio;
    int32_t  dbg_scoid;        /* last vision connection the loop knew  */
    double   dbg_hb_age_ms;    /* how old its last heartbeat was        */

    uint32_t event_head;
    vg_event_t events[VG_EVENT_RING];
} vg_telemetry_t;

#endif /* VIGIL_H */
