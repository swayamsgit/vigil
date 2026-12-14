/*
 * vigilctl.c - the operator's handle on the safety loop.
 *
 * A plant engineer does not want a serial console and a restart. This is the
 * one interface the machine has for a person: ask what the loop thinks, stop
 * it, and put it back under command once the fault is actually gone.
 *
 *   vigilctl status            what the loop knows, right now
 *   vigilctl stop              stop the machine
 *   vigilctl arm ["why"]       clear the latch, if the fault is gone
 *
 * The arm is the interesting one. A safety device that can be talked back
 * into running by a message is weaker than one that latches forever, so the
 * loop does not take the caller's word for it: it looks for a connected,
 * heartbeating planner itself and refuses while either is missing. What the
 * operator gets is attribution - the re-arm is recorded with the connection
 * that asked - not authority over the check.
 *
 * Exit status: 0 for accepted, 2 for refused, 1 for anything else.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>

#include "vigil.h"
#include "vg_time.h"

static const char *arm_result_name(int r)
{
    switch (r) {
    case VG_ARM_OK:            return "accepted";
    case VG_ARM_NOT_OPERATOR:  return "refused: this connection is not the registered operator";
    case VG_ARM_ALREADY_ARMED: return "refused: the machine is already under command";
    case VG_ARM_NO_VISION:     return "refused: no planner is connected";
    case VG_ARM_VISION_SILENT: return "refused: the planner is connected but not heartbeating";
    default:                   return "refused: unknown";
    }
}

static void print_status(const vg_status_reply_t *r, int deadline_ms)
{
    printf("state        %s", r->stopped_for == VG_STOP_NONE ? "under command" : "STOPPED");
    if (r->stopped_for != VG_STOP_NONE)
        printf(" (%s)", vg_stop_reason_name((int)r->stopped_for));
    printf("\n");
    printf("uptime       %.1f s\n", r->uptime_s);
    printf("loop         %u ticks\n", r->ticks);
    printf("stops        %u, last %.2f ms, worst %.2f ms, deadline %d ms\n",
           r->stops, r->last_stop_ms, r->worst_stop_ms, deadline_ms);
    printf("proposals    %u, %u denied\n", r->proposals, r->denied);
    printf("planner      %s", r->vision_state == 1 ? "connected" :
                             r->vision_state == 3 ? "silent" :
                             r->vision_state == 2 ? "gone" : "absent");
    if (r->hb_age_ms >= 0.0)
        printf(", last beat %.0f ms ago", r->hb_age_ms);
    printf("\n");
    printf("re-arms      %u\n", r->arms);
}

int main(int argc, char **argv)
{
    int    coid;
    int    rc;
    vg_register_t reg;
    vg_register_reply_t rrep;
    vg_arm_t  msg;
    vg_status_reply_t rep;
    const char *cmd = argc > 1 ? argv[1] : "status";

    coid = name_open(VG_SUPERVISOR, 0);
    if (coid < 0) {
        fprintf(stderr, "vigilctl: no safety loop is running (%s)\n", strerror(errno));
        return 1;
    }

    /* Register first. The loop keeps the connection that registered as the
     * operator, and it is that connection, not a name in a message, that
     * decides who may re-arm. */
    memset(&reg, 0, sizeof(reg));
    reg.type    = VG_MSG_REGISTER;
    reg.magic   = VG_SESSION_TOKEN;
    reg.role    = VG_ROLE_OPERATOR;
    memset(&rrep, 0, sizeof(rrep));
    if (MsgSend(coid, &reg, sizeof(reg), &rrep, sizeof(rrep)) == -1) {
        fprintf(stderr, "vigilctl: the loop would not answer a registration: %s\n", strerror(errno));
        ConnectDetach(coid);
        return 1;
    }

    memset(&msg, 0, sizeof(msg));
    msg.magic = VG_SESSION_TOKEN;

    if (!strcmp(cmd, "status")) {
        msg.type = VG_MSG_STATUS;
        rc = MsgSend(coid, &msg, sizeof(msg), &rep, sizeof(rep));
        if (rc == -1) {
            fprintf(stderr, "vigilctl: status failed: %s\n", strerror(errno));
            ConnectDetach(coid);
            return 1;
        }
        print_status(&rep, VG_STOP_DEADLINE_MS);
        ConnectDetach(coid);
        return 0;
    }

    if (!strcmp(cmd, "stop")) {
        msg.type = VG_MSG_STOP;
        rc = MsgSend(coid, &msg, sizeof(msg), &rep, sizeof(rep));
        if (rc == -1) {
            fprintf(stderr, "vigilctl: stop failed: %s\n", strerror(errno));
            ConnectDetach(coid);
            return 1;
        }
        printf("stopped, reason %s\n", vg_stop_reason_name((int)rep.stopped_for));
        ConnectDetach(coid);
        return 0;
    }

    if (!strcmp(cmd, "arm")) {
        msg.type = VG_MSG_ARM;
        if (argc > 2) {
            size_t n = 0;
            for (int i = 2; i < argc; i++) {
                int w = snprintf(msg.why + n, sizeof(msg.why) - n, "%s%s",
                                 i > 2 ? " " : "", argv[i]);
                if (w < 0 || (size_t)w >= sizeof(msg.why) - n)
                    break;
                n += (size_t)w;
            }
        } else {
            snprintf(msg.why, sizeof(msg.why), "operator");
        }
        rc = MsgSend(coid, &msg, sizeof(msg), &rep, sizeof(rep));
        if (rc == -1) {
            fprintf(stderr, "vigilctl: arm failed: %s\n", strerror(errno));
            ConnectDetach(coid);
            return 1;
        }
        printf("arm          %s\n", arm_result_name(rep.accepted));
        if (rep.accepted == VG_ARM_OK)
            printf("re-arms      %u\n", rep.arms);
        ConnectDetach(coid);
        return rep.accepted == VG_ARM_OK ? 0 : 2;
    }

    fprintf(stderr, "usage: vigilctl status | stop | arm [why]\n");
    ConnectDetach(coid);
    return 1;
}
