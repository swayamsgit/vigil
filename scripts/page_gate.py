#!/usr/bin/env python3
"""Stamp the page's own figures from this build's ledger, then assert they agree.

The page fetches runs.json at load and rewrites its figures from it, so a
browser shows this build's numbers. What the markup carries is a snapshot of
whatever build the page was written on: the footer's run id and build, and the
two cards beside it. Anything that reads the page without running the script
(a crawler, a cache holding yesterday's bytes, a person whose script failed)
sees that snapshot instead, and a page that dates itself to another build next
to a ledger that says otherwise is worse than no page at all.

So: rewrite those literals from the ledger, then assert the whole file agrees
with the ledger beside it. Exit non-zero if it does not, which fails the build
before anything is uploaded and leaves the live page as it is.
"""
import json
import re
import sys


def fail(msg):
    print("::error title=page gate::" + msg)
    sys.exit(1)


def main():
    if len(sys.argv) != 3:
        print("usage: page_gate.py <index.html> <runs.json>")
        sys.exit(2)
    page_path, ledger_path = sys.argv[1], sys.argv[2]

    with open(ledger_path, encoding="utf-8") as fh:
        ledger = json.load(fh)

    run_id = str(ledger.get("run_id") or "").strip()
    sha = str(ledger.get("sha") or "").strip()
    if not run_id:
        fail("the ledger has no run id, so the page cannot be dated to this build")
    if not sha:
        fail("the ledger has no sha, so the page cannot be dated to this build")
    sha7 = sha[:7]

    summary = ledger.get("summary") or {}
    median = summary.get("median_ms")
    iso = (ledger.get("starvation") or {}).get("harsh-iso") or {}
    ticks = iso.get("ticks")
    window_ms = iso.get("window_ms")

    with open(page_path, encoding="utf-8") as fh:
        page = fh.read()

    if 'id="cfoot"' not in page:
        fail("the page has no cfoot element: the footer is the thing that dates the page")

    footer = "one guest · one boot · run %s · build %s · ledger ui/runs.json" % (run_id, sha7)

    def stamp(pattern, replacement, label):
        nonlocal page
        new, n = re.subn(pattern, replacement, page, count=1)
        if n != 1:
            print("page gate: %s not found, left as written" % label)
            return False
        page = new
        return True

    stamped = []
    if stamp(r'(id="cfoot"[^>]*>)(.*?)(</div>)',
             lambda m: m.group(1) + footer + m.group(3), "footer"):
        stamped.append("footer")

    if isinstance(median, (int, float)):
        if stamp(r'(id="c3">)([^<]*)(</span>)',
                 lambda m: m.group(1) + ("%.2f" % median) + m.group(3), "median stop"):
            stamped.append("median")

    if isinstance(ticks, (int, float)):
        if stamp(r'(id="c4">)([^<]*)(</span>)',
                 lambda m: m.group(1) + ("{:,}".format(int(ticks))) + m.group(3), "loop wakes"):
            stamped.append("ticks")

    if isinstance(ticks, (int, float)) and isinstance(window_ms, (int, float)):
        label = "loop wakes in %.2f s of a load that never yields" % (window_ms / 1000.0)
        if stamp(r'(id="c4k">)(.*?)(</div>)',
                 lambda m: m.group(1) + label + m.group(3), "loop wakes label"):
            stamped.append("window label")

    with open(page_path, "w", encoding="utf-8") as fh:
        fh.write(page)

    # Now hold the file to the ledger. Every run id and build id the page states
    # has to be this build's; one stale copy is enough to make the rest look made up.
    stale = [r for r in re.findall(r"run (\d{6,})", page) if r != run_id]
    if stale:
        fail("the page states run %s but the ledger beside it is run %s"
             % (", ".join(sorted(set(stale))), run_id))

    stale_builds = [b for b in re.findall(r"build ([0-9a-f]{7})", page) if b != sha7]
    if stale_builds:
        fail("the page states build %s but the ledger beside it is build %s"
             % (", ".join(sorted(set(stale_builds))), sha7))

    if 'fetch(\'runs.json\')' not in page and 'fetch("runs.json")' not in page:
        fail("the page does not read runs.json, so its figures are not the ledger's")

    m = re.search(r'id="cfoot"[^>]*>(.*?)</div>', page, re.S)
    if not m or run_id not in m.group(1) or sha7 not in m.group(1):
        fail("the footer does not carry run %s and build %s" % (run_id, sha7))

    print("page gate: footer reads run %s build %s; stamped %s"
          % (run_id, sha7, ", ".join(stamped) or "nothing"))
    if isinstance(median, (int, float)):
        print("page gate: median stop %.2f ms, loop wakes %s in %.2f s"
              % (median, ("{:,}".format(int(ticks)) if isinstance(ticks, (int, float)) else "?"),
                 (window_ms or 0) / 1000.0))


if __name__ == "__main__":
    main()
