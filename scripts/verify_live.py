#!/usr/bin/env python3
"""Read the published page and check it dates itself to the build that just ran.

The build-time gate checks the page against the ledger it ships with. This one
checks what the world actually gets: the bytes on the live URL, and the ledger
served beside them. It is the check that catches a deploy that published an old
artefact, a Pages deployment that lost a race, or an edge cache still holding
yesterday's page. A page that shows another build's numbers next to this
build's ledger is the failure this exists for.

Retries, because Pages takes a little while to serve new bytes everywhere.
"""
import argparse
import json
import re
import sys
import time
import urllib.request


def get(url):
    req = urllib.request.Request(url, headers={
        "Cache-Control": "no-cache",
        "Pragma": "no-cache",
        "User-Agent": "vigil-page-verify",
    })
    with urllib.request.urlopen(req, timeout=30) as resp:
        return resp.read().decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default="https://swayamsgit.github.io/vigil/")
    ap.add_argument("--ledger", default="site/runs.json")
    ap.add_argument("--attempts", type=int, default=24)
    ap.add_argument("--sleep", type=float, default=10.0)
    args = ap.parse_args()

    base = args.base if args.base.endswith("/") else args.base + "/"
    with open(args.ledger, encoding="utf-8") as fh:
        expected = json.load(fh)
    want_run = str(expected.get("run_id") or "")
    want_sha = str(expected.get("sha") or "")[:7]
    if not want_run or not want_sha:
        print("::error title=page verify::this build's ledger has no run id or sha")
        sys.exit(1)

    last = "nothing fetched"
    for attempt in range(1, args.attempts + 1):
        stamp = int(time.time() * 1000)
        try:
            page = get("%sindex.html?cb=%d" % (base, stamp))
            served = json.loads(get("%sruns.json?cb=%d" % (base, stamp)))
        except Exception as exc:  # network, 404, JSON - all retryable here
            last = "fetch failed: %s" % exc
            print("page verify: attempt %d: %s" % (attempt, last))
            time.sleep(args.sleep)
            continue

        served_run = str(served.get("run_id") or "")
        served_sha = str(served.get("sha") or "")[:7]
        m = re.search(r'id="cfoot"[^>]*>(.*?)</div>', page, re.S)
        footer = m.group(1) if m else ""
        f_run = (re.search(r"run (\d{6,})", footer) or [None, ""])[1] if footer else ""
        f_build = (re.search(r"build ([0-9a-f]{7})", footer) or [None, ""])[1] if footer else ""

        last = "served page says run %s build %s; served ledger says run %s build %s; this build is run %s build %s" % (
            f_run or "?", f_build or "?", served_run or "?", served_sha or "?", want_run, want_sha)

        if f_run == want_run and f_build == want_sha and served_run == want_run and served_sha == want_sha:
            print("page verify: the live page dates itself to this build")
            print("page verify: footer reads: %s" % footer.strip())
            sys.exit(0)

        print("page verify: attempt %d: %s" % (attempt, last))
        time.sleep(args.sleep)

    print("::error title=page verify::the live page does not match this build after %d attempts" % args.attempts)
    print("page verify: %s" % last)
    sys.exit(1)


if __name__ == "__main__":
    main()
