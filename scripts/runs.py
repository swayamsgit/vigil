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

# The comparison is the experiment. The starvation run with the priority gap
# has to hold its deadline, and the identical run without the gap has to miss
# it. If either stops being true the build fails: that would mean the gap was
# not what met the deadline, and the entry would have nothing to show.
MUST_HOLD = ("harsh-iso",)
MUST_MISS = ("harsh-control",)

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
STOP = re.compile(r"VIGIL-STOP stop=(\d+) t_ms=(-?\d+) latency_ms=([0-9.]+)"
                  r"(?: v_before=(-?[0-9.]+))? reason=(\d+)")
# The verdict line is key=value throughout, so it is read as a dict rather
# than by position: a field added to it must never silently shift the ones
# that were already there.
VERDICT = re.compile(r"^fault=\S+ .*\bresult=(?:HELD|MISSED)$")


def verdict_fields(line):
    out = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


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
                    # measured the instant before the stop: a stop is a step
                    # to zero, and this is the height of the step
                    "v_before": float(m.group(4)) if m.group(4) is not None else None,
                    "reason": int(m.group(5)),
                    "reason_name": REASONS.get(int(m.group(5)), "?"),
                }
            )
            continue
        m = VERDICT.match(line)
        if m:
            f = verdict_fields(line)
            cur["result"] = f.get("result")
            # Which population this run belongs to. The page has to tell the
            # supervised runs from the control, and "isolation off" is not
            # the same question: the polite-load control runs still have the
            # supervisor, they just have it at a lower priority.
            cur["role"] = "control" if cur["cfg"] in MUST_MISS else "supervised"
            cur["fault"] = f.get("fault")
            cur["isolation"] = f.get("isolation")
            cur["detect_ms"] = float(f.get("detect_ms", "0"))
            cur["kill_to_zero_ms"] = float(f.get("kill_to_zero_ms", "-1"))
            cur["window_ms"] = int(f.get("window_ms", "0"))
            cur["window_ticks"] = int(f.get("window_ticks", "0"))
            cur["window_expected"] = int(f.get("window_expected", "0"))
            cur["window_stops"] = int(f.get("window_stops", "0"))
            cur["fault_to_zero_ms"] = float(f.get("fault_to_zero_ms", "-1"))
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
    # Two populations, and they must never be added together. A supervised
    # run is one that has to hold; the control is the same fault with the
    # guarantee removed, and its numbers are the ones that are supposed to be
    # bad. A summary that mixed them reported a build HELD next to an
    # 11.9-second stop, which is true of neither population.
    held_runs = [r for r in runs if r["cfg"] not in MUST_MISS]
    ctrl_runs = [r for r in runs if r["cfg"] in MUST_MISS]
    latencies = [s["latency_ms"] for r in held_runs for s in r["stops"]]
    ctrl_latencies = [s["latency_ms"] for r in ctrl_runs for s in r["stops"]]
    by_cfg = {}
    for r in runs:
        by_cfg.setdefault(r["cfg"], []).extend(s["latency_ms"] for s in r["stops"])
    by_reason = {}
    for r in runs:
        for s in r["stops"]:
            by_reason.setdefault(s["reason_name"], []).append(s["latency_ms"])

    held = [r for r in runs if r["cfg"] not in MUST_MISS]
    bad = [r for r in held if r["result"] != "HELD"]
    no_stop = [r for r in held if not r["stops"]]
    wrong_way = [r for r in runs if r["cfg"] in MUST_MISS and r["result"] != "MISSED"]
    missing = [c for c in MUST_HOLD + MUST_MISS if not any(r["cfg"] == c for r in runs)]

    doc = {
        "generated": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "sha": os.environ.get("GITHUB_SHA", ""),
        "run_id": os.environ.get("GITHUB_RUN_ID", ""),
        "deadline_ms": 20,
        "watchdog_ms": 40,
        "runs": runs,
        "summary": {
            "runs": len(held_runs),
            "stops": len(latencies),
            "worst_ms": round(max(latencies), 2) if latencies else None,
            "median_ms": round(statistics.median(latencies), 2) if latencies else None,
            "all": spread(latencies),
            "by_cfg": {k: spread(v) for k, v in sorted(by_cfg.items())},
            "by_reason": {k: spread(v) for k, v in sorted(by_reason.items())},
            # the supervised runs, and only those
            "result": "HELD" if held_runs and not bad and not no_stop else "MISSED",
            # the control, which is supposed to be the bad one
            "control_runs": len(ctrl_runs),
            "control_stops": len(ctrl_latencies),
            "control_worst_ms": round(max(ctrl_latencies), 2) if ctrl_latencies else None,
            "control_result": ("MISSED" if ctrl_runs and all(r["result"] == "MISSED" for r in ctrl_runs)
                               else ("HELD" if ctrl_runs else None)),
            "total_runs": len(runs),
            "total_stops": len(latencies) + len(ctrl_latencies),
        },
        # the starvation pair: what the load that never yields did, kept next
        # to the runs that have to hold so the two can never be confused
        "starvation": {r["cfg"]: {"result": r["result"],
                                  "window_ms": r.get("window_ms", 0),
                                  "ticks": r.get("window_ticks", 0),
                                  "ticks_expected": r.get("window_expected", 0),
                                  "stops_in_window": r.get("window_stops", 0),
                                  "fault_to_zero_ms": r.get("fault_to_zero_ms", -1)}
                       for r in runs if r["cfg"] in MUST_HOLD + MUST_MISS},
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
    for c in missing:
        print("gate: no %s run in the console at all: the comparison is missing" % c)
        ok = False
    for r in wrong_way:
        print("gate: %s rep %d ended %s; the control run has to miss, or the "
              "priority gap is not what met the deadline" % (r["cfg"], r["rep"], r["result"]))
        ok = False

    s = doc["summary"]
    print("runs=%d stops=%d worst=%.2f ms" % (s["runs"], s["stops"], s["worst_ms"] or -1))
    for k, v in s["by_cfg"].items():
        print("  %-14s n=%-3d min=%.2f median=%.2f p95=%.2f max=%.2f"
              % (k, v["n"], v["min_ms"], v["median_ms"], v["p95_ms"], v["max_ms"]))
    for c in MUST_HOLD + MUST_MISS:
        rows = [r for r in runs if r["cfg"] == c]
        if not rows:
            continue
        ticks = [r.get("window_ticks", 0) for r in rows]
        exp = max([r.get("window_expected", 0) for r in rows] or [0])
        fz = [r.get("fault_to_zero_ms", -1) for r in rows]
        print("  %-14s %s  loop ticks %s of %d  kill to zero %s ms"
              % (c, rows[0]["result"], "/".join(str(t) for t in ticks), exp,
                 "/".join("%.1f" % v for v in fz)))
    print("gate: %s" % ("every isolated run held the deadline, and the control run missed it"
                        if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
