#!/usr/bin/env python3
"""Make sure the boot image carries the adaptive partitioning module.

QNX enables adaptive partitioning with a [module=aps] module loaded before
procnto. mkqnximage does not always put it in. This edits the generated
buildfile in place, and reports exactly what it did so the pipeline log says
which case we are in.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".")
build = root / "output" / "build"
files = sorted(build.glob("*.build"))
if not files:
    print("no buildfile found under", build)
    sys.exit(2)

changed = False
for f in files:
    text = f.read_text()
    if "module=aps" in text:
        print(f"{f}: adaptive partitioning module already present")
        continue
    lines = text.splitlines(keepends=True)
    out = []
    for line in lines:
        if "procnto" in line and "module=aps" not in line:
            indent = line[: len(line) - len(line.lstrip())]
            out.append(f"{indent}[module=aps] \\\n")
            print(f"{f}: inserted [module=aps] before procnto")
            changed = True
        out.append(line)
    f.write_text("".join(out))

print("aps module added" if changed else "nothing to change")
