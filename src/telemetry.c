/*
 * telemetry.c - read the shared telemetry block and print it.
 *   telemetry            a line a second, for a human or a serial log
 *   telemetry --json     one JSON object, for the pipeline evidence
 *   telemetry --once     one human line, for a script
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vigil.h"
#include "vg_time.h"
#include "vg_telemetry.h"
#include "vg_json.h"

int main(int argc, char **argv)
{
    int as_json = 0, once = 0;
    vg_telemetry_t *tel;
    char buf[8192];

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json")) as_json = 1;
        if (!strcmp(argv[i], "--once")) once = 1;
    }

    tel = vg_telemetry_open(0, 50);
    if (!tel) {
        fprintf(stderr, "telemetry: no shared block (%s)\n", strerror(errno));
        return 1;
    }

    for (;;) {
        if (as_json) {
            vg_json(buf, sizeof(buf), tel);
            printf("%s\n", buf);
        } else {
            printf("t=%6.1fs  loop %6u ticks  worst %6.2f ms  stops %u  last-stop %6.2f ms  "
                   "worst-stop %6.2f ms  deadline %d ms  misses %u  vision %u  hog %5.1f%%  v=%6.3f\n",
                   (double)tel->uptime_ns / 1e9, tel->loop_ticks, tel->loop_worst_ms,
                   tel->stops, tel->last_stop_latency_ms, tel->worst_stop_latency_ms,
                   VG_STOP_DEADLINE_MS, tel->deadline_misses, tel->vision_state,
                   tel->hog_cpu_pct, tel->applied_velocity);
        }
        fflush(stdout);
        if (once) return 0;
        sleep(1);
    }
    return 0;
}
