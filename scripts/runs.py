#!/usr/bin/env python3
"""Turn a night of guest runs into one ledger.

The guest console is the evidence: every run announces itself, every stop the
actuator made is printed as one VIGIL-STOP line, and every run ends with the
launcher's own verdict. This reads that console and writes site/runs.json,
which is what the interface plots and what the README quotes.

It also holds the gate. A run that missed its deadline fails the build here,
so a good average can never hide a bad stop.

    scripts/runs.py <serial.log> <out.json> [--expect N]
"""
import json
import os
import re
import statistics
import sys
import datetime

# Runs whose result is the point of the run either way: the harsh control is
# the one expected to miss, so it is reported and not gated.
INFORMATIONAL = ("harsh-control",)

REASONS = {
    0: "none",
    1: "planner died",
    2: "heartbeat lost",
    3: "envelope",
    4: "stale command",
    5: "unauthorised",
    6: "deadman",
    7: "watchdog",
    8: "operator",
}

BEGIN = re.compile(r"VIGIL-RUN-BEGIN cfg=(\S+) rep=(\d+)")
STOP = re.compile(r"VIGIL-STOP stop=(\d+) t_ms=(-?\d+) latency_ms=([0-9.]+) reason=(\d+)")
VERDICT = re.compile(
    r"^fault=(\S+) isolation=(\S+) stops=(\d+) deadman=(\d+) latches=(\d+) disconnects=(\d+) "
    r"detect_ms=([0-9.]+) stop_ms=([0-9.]+) worst_stop_ms=([0-9.]+) cmds=(\d+) ticks=(\d+) "
    r"scoid=(-?\d+) hb_age_ms=(-?[0-9.]+) kill_to_zero_ms=(-?[0-9.]+) stops_seen=(\d+) "
    r"result=(HELD|MISSED)$"
)


def parse(path):
    runs = []
    cur = None
    for line in open(path, errors="replace"):
        line = line.strip()
        m = BEGIN.search(line)
        if m:
            cur = {
                "cfg": m.group(1),
                "rep": int(m.group(2)),
                "stops": [],
                "result": None,
                "fault": None,
                "isolation": None,
                "detect_ms": None,
                "kill_to_zero_ms": None,
                "verdict": None,
            }
            runs.append(cur)
            continue
        if cur is None:
            continue
        m = STOP.search(line)
        if m:
            cur["stops"].append(
                {
                    "n": int(m.group(1)),
                    "t_ms": int(m.group(2)),
                    "latency_ms": float(m.group(3)),
                    "reason": int(m.group(4)),
                    "reason_name": REASONS.get(int(m.group(4)), "?"),
                }
            )
            continue
        m = VERDICT.match(line)
        if m:
            cur["result"] = m.group(16)
            cur["fault"] = m.group(1)
            cur["isolation"] = m.group(2)
            cur["detect_ms"] = float(m.group(7))
            cur["kill_to_zero_ms"] = float(m.group(14))
            cur["verdict"] = line
    return runs


def spread(values):
    if not values:
        return None
    s = sorted(values)
    return {
        "n": len(s),
        "min_ms": round(s[0], 2),
        "median_ms": round(statistics.median(s), 2),
        "p95_ms": round(s[min(len(s) - 1, int(round(0.95 * (len(s) - 1))))], 2),
        "max_ms": round(s[-1], 2),
    }


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    log, out = sys.argv[1], sys.argv[2]
    expect = 0
    if "--expect" in sys.argv:
        expect = int(sys.argv[sys.argv.index("--expect") + 1])

    runs = parse(log)
    latencies = [s["latency_ms"] for r in runs for s in r["stops"]]
    by_cfg = {}
    for r in runs:
        by_cfg.setdefault(r["cfg"], []).extend(s["latency_ms"] for s in r["stops"])
    by_reason = {}
    for r in runs:
        for s in r["stops"]:
            by_reason.setdefault(s["reason_name"], []).append(s["latency_ms"])

    bad = [r for r in runs if r["result"] != "HELD" and r["cfg"] not in INFORMATIONAL]
    no_stop = [r for r in runs if not r["stops"] and r["cfg"] not in INFORMATIONAL]

    doc = {
        "generated": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "sha": os.environ.get("GITHUB_SHA", ""),
        "run_id": os.environ.get("GITHUB_RUN_ID", ""),
        "deadline_ms": 20,
        "watchdog_ms": 40,
        "runs": runs,
        "summary": {
            "runs": len(runs),
            "stops": len(latencies),
            "worst_ms": round(max(latencies), 2) if latencies else None,
            "all": spread(latencies),
            "by_cfg": {k: spread(v) for k, v in sorted(by_cfg.items())},
            "by_reason": {k: spread(v) for k, v in sorted(by_reason.items())},
            "result": "HELD" if runs and not bad and not no_stop else "MISSED",
        },
        # what the load that never yields did, kept next to the runs that
        # have to hold so the two can never be confused
        "control": {r["cfg"]: {"result": r["result"],
                               "worst_ms": round(max([s["latency_ms"] for s in r["stops"]] or [0]), 2)}
                    for r in runs if r["cfg"] in INFORMATIONAL},
    }

    with open(out, "w") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")

    # The gate.
    ok = True
    if expect and len(runs) < expect:
        print("gate: %d runs, expected %d" % (len(runs), expect))
        ok = False
    if not runs:
        print("gate: no runs found in the console at all")
        ok = False
    for r in bad:
        print("gate: %s rep %d ended %s" % (r["cfg"], r["rep"], r["result"]))
        ok = False
    for r in no_stop:
        print("gate: %s rep %d recorded no stop" % (r["cfg"], r["rep"]))
        ok = False

    s = doc["summary"]
    print("runs=%d stops=%d worst=%.2f ms" % (s["runs"], s["stops"], s["worst_ms"] or -1))
    for k, v in s["by_cfg"].items():
        print("  %-14s n=%-3d min=%.2f median=%.2f p95=%.2f max=%.2f"
              % (k, v["n"], v["min_ms"], v["median_ms"], v["p95_ms"], v["max_ms"]))
    print("gate: %s" % ("all runs held the deadline" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
