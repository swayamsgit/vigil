#ifndef VG_JSON_H
#define VG_JSON_H

#include <stdio.h>
#include <string.h>
#include "vigil.h"
#include "vg_time.h"

/* Render the shared telemetry as JSON. Written by hand, no dependencies. */
static inline int vg_json(char *out, size_t cap, const vg_telemetry_t *t)
{
    int n = 0;
    uint32_t head = t->event_head;

    n += snprintf(out + n, cap - n,
        "{"
        "\"uptime_s\":%.3f,"
        "\"loop\":{\"ticks\":%u,\"overruns\":%u,\"worst_ms\":%.3f,\"last_ms\":%.3f,\"cpu_pct\":%.2f},"
        "\"decisions\":{\"proposals\":%u,\"allowed\":%u,\"denied\":%u,\"stops\":%u,\"deadline_misses\":%u},"
        "\"stop\":{\"last_ms\":%.3f,\"worst_ms\":%.3f,\"reason\":%d,\"reason_name\":\"%s\",\"deadline_ms\":%d},"
        "\"machine\":{\"cmd_velocity\":%.4f,\"applied_velocity\":%.4f,\"position\":%.4f},"
        "\"adaptive\":{\"vision_state\":%u,\"vision_hz\":%.2f,\"hog_cpu_pct\":%.1f},"
        "\"isolation\":{\"active\":%d,\"safety_prio\":%d,\"adaptive_prio\":%d},"
        "\"events\":[",
        (double)t->uptime_ns / 1e9,
        t->loop_ticks, t->loop_overruns, t->loop_worst_ms, t->loop_last_ms, t->safety_cpu_pct,
        t->proposals, t->allowed, t->denied, t->stops, t->deadline_misses,
        /* The plant measures the stop at the actuator, which is the number
         * the interface is about. The loop's own copy stays zero until it
         * reads one back, and a stop shown as 0.00 ms is worse than none. */
        t->plant_last_stop_ms > 0.0 ? t->plant_last_stop_ms : t->last_stop_latency_ms,
        t->plant_worst_stop_ms > 0.0 ? t->plant_worst_stop_ms : t->worst_stop_latency_ms,
        t->last_stop_reason,
        vg_stop_reason_name(t->last_stop_reason), VG_STOP_DEADLINE_MS,
        t->cmd_velocity, t->applied_velocity, t->position,
        t->vision_state, t->vision_hz, t->hog_cpu_pct,
        t->iso_active, t->iso_safety_prio, t->iso_adaptive_prio);

    /* last 12 events, oldest first */
    uint32_t count = head < 12 ? head : 12;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t idx = (head - count + i) % VG_EVENT_RING;
        const vg_event_t *e = &t->events[idx];
        n += snprintf(out + n, cap - n,
            "%s{\"t\":%.3f,\"kind\":%d,\"reason\":%d,\"latency_ms\":%.3f,\"velocity\":%.3f,\"text\":\"%s\"}",
            i ? "," : "",
            (double)e->ts_ns / 1e9, e->kind, e->reason, e->latency_ms, e->velocity, e->text);
        if (n >= (int)cap - 64) break;
    }
    n += snprintf(out + n, cap - n, "]}");
    return n;
}

#endif
