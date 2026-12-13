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
for prog in plant supervisor watchdog vision loadgen telemetry uiserver launch; do
    printf '[uid=0 gid=0 perms=0755] /vigil/%s=%s/%s\n' "$prog" "$REPO" "$prog" >> "$SNIP/system_files.custom"
done
printf '[uid=0 gid=0 perms=0644] /vigil/ui/index.html=%s/ui/index.html\n' "$REPO" >> "$SNIP/system_files.custom"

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
    r=$((r + 1))
done

# The load the priority gap exists for: a hog that never yields. Everything
# below it starves, including the serial console and the interface, so these
# two runs are recorded only by the launcher's own verdict at the end. They go
# last so a starved console cannot hold up anything that matters.
run harsh-iso     1 --fault harsh
run harsh-control 1 --fault harsh --no-isolation

echo "=== VIGIL: done ==="
EOS

echo "snippets written to $SNIP"
cat "$SNIP/system_files.custom"
