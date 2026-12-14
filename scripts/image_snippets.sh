#!/bin/sh
# Put Vigil into the QEMU image and run the timeline at boot.
#
# mkqnximage customises an image through snippet files in local/snippets.
# system_files.custom adds files to the system partition (mounted at
# /system), and post_start.custom runs at the end of startup.sh with the
# console as stdout - which is exactly the evidence we want: the guest's own
# words, captured in output/qemu.out.
#
#   scripts/image_snippets.sh <image-dir> [repo-dir]
set -eu

VMDIR="${1:-$HOME/vm}"
REPO="${2:-$(pwd)}"
SNIP="$VMDIR/local/snippets"

mkdir -p "$SNIP"

: > "$SNIP/system_files.custom"
for prog in plant supervisor watchdog vision loadgen telemetry uiserver launch vigilctl; do
    printf '[uid=0 gid=0 perms=0755] /vigil/%s=%s/%s\n' "$prog" "$REPO" "$prog" >> "$SNIP/system_files.custom"
done
for f in index.html live.html still.png; do
    [ -f "$REPO/ui/$f" ] && printf '[uid=0 gid=0 perms=0644] /vigil/ui/%s=%s/ui/%s\n' "$f" "$REPO" "$f" >> "$SNIP/system_files.custom"
done

cat > "$SNIP/post_start.custom" <<'EOS'
echo "=== VIGIL: what landed in the image ==="
ls -la /system/vigil || echo "no /system/vigil"
cd /system/vigil || exit 1

# One run of the timeline. The launcher prints one VIGIL-STOP line per stop it
# saw at the actuator and leaves its verdict in /dev/shmem; both go to the
# console, which is the only evidence that survives the guest.
run() {
    cfg="$1"
    rep="$2"
    shift 2
    echo "VIGIL-RUN-BEGIN cfg=$cfg rep=$rep"
    ./launch --auto "$@"
    echo "VIGIL-RUN-END cfg=$cfg rep=$rep exit=$?"
    cat /dev/shmem/vigil-verdict.txt
    rm -f /dev/shmem/vigil-verdict.txt
}

# Three repetitions of every condition, in the same guest, one after another.
# A single run per condition is a story; three is a spread.
REPS=3
r=1
while [ "$r" -le "$REPS" ]; do
    run kill-iso       "$r"
    run kill-control   "$r" --no-isolation
    run stall-iso      "$r" --fault stall
    run stall-control  "$r" --no-isolation --fault stall
    run watchdog       "$r" --fault supervisor
    run rogue-iso      "$r" --fault rogue
    run rogue-control  "$r" --no-isolation --fault rogue
    run recover        "$r" --fault recover
    r=$((r + 1))
done

# The load that never yields, last, because it is the one that can leave the
# machine in a strange place. Six seconds of four threads at 55 holding the
# CPU with no yields, the planner killed 200 ms into it. With the priority
# gap the loop stops the machine inside its deadline; without it nothing
# runs at all until the window closes, and the actuator is still moving six
# seconds after the fault. The launcher prints both from stamps taken inside
# the window, because the console is dark for the whole of it.
r=1
while [ "$r" -le "$REPS" ]; do
    run harsh-iso      "$r" --fault harsh
    run harsh-control  "$r" --no-isolation --fault harsh
    r=$((r + 1))
done

echo "=== VIGIL: done ==="
EOS

echo "snippets written to $SNIP"
cat "$SNIP/system_files.custom"
