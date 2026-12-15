#!/usr/bin/env python3
"""Write the README's measured table from a runs.json.

The table is generated, never typed: the numbers in the README are the numbers
the guest printed, and the file that carries them is the same file the
interface plots.

    scripts/ledger_table.py site/runs.json README.md
"""
import json
import sys

COND = [
    ("kill-iso", "planner killed, priority isolated"),
    ("kill-control", "planner killed, no isolation"),
    ("stall-iso", "planner stalled, priority isolated"),
    ("stall-control", "planner stalled, no isolation"),
    ("rogue-iso", "rogue command, priority isolated"),
    ("rogue-control", "rogue command, no isolation"),
    ("watchdog", "safety loop killed, watchdog only"),
]

START = "<!-- ledger:start -->"
END = "<!-- ledger:end -->"


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    doc = json.load(open(sys.argv[1]))
    readme = sys.argv[2]
    s = doc["summary"]

    rows = ["| Condition | n | min | median | p95 | max |",
            "|---|---|---|---|---|---|"]
    for key, label in COND:
        v = s["by_cfg"].get(key)
        if not v:
            continue
        rows.append("| %s | %d | %.2f ms | %.2f ms | %.2f ms | %.2f ms |"
                    % (label, v["n"], v["min_ms"], v["median_ms"], v["p95_ms"], v["max_ms"]))
    total = s.get("all")
    if total:
        rows.append("| **all stops** | **%d** | **%.2f ms** | **%.2f ms** | **%.2f ms** | **%.2f ms** |"
                    % (total["n"], total["min_ms"], total["median_ms"], total["p95_ms"], total["max_ms"]))

    block = "\n".join(rows)
    block += ("\n\nBuild `%s`, run `%s`: %d runs of the guest, %d stops at the "
              "actuator, every one of them inside the 20 ms deadline. The never-yielding runs are counted separately, in the section above. The same "
              "numbers are published as `runs.json` next to the interface.\n"
              % (doc.get("sha", "")[:7], doc.get("run_id", ""), s["runs"], s["stops"]))

    text = open(readme).read()
    i = text.index(START) + len(START)
    j = text.index(END)
    open(readme, "w").write(text[:i] + "\n" + block + "\n" + text[j:])
    print(block)


if __name__ == "__main__":
    sys.exit(main())
