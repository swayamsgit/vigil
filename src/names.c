#include <stdio.h>

#include "vigil.h"

const char *vg_stop_reason_name(int r)
{
    switch (r) {
    case VG_STOP_NONE:             return "none";
    case VG_STOP_VISION_DIED:      return "vision-died";
    case VG_STOP_HEARTBEAT_LOST:   return "heartbeat-lost";
    case VG_STOP_ENVELOPE:         return "envelope";
    case VG_STOP_STALE_COMMAND:    return "stale-command";
    case VG_STOP_UNAUTHORISED:     return "unauthorised";
    case VG_STOP_DEADMAN:          return "deadman";
    case VG_STOP_WATCHDOG:         return "watchdog";
    case VG_STOP_OPERATOR:         return "operator";
    default:                       return "?";
    }
}

const char *vg_rule_name(int r)
{
    switch (r) {
    case VG_RULE_OK:         return "ok";
    case VG_RULE_IDENTITY:   return "identity";
    case VG_RULE_ENVELOPE:   return "envelope";
    case VG_RULE_FRESHNESS:  return "freshness";
    case VG_RULE_HEARTBEAT:  return "heartbeat";
    case VG_RULE_LATCHED:    return "latched";
    default:                 return "?";
    }
}
