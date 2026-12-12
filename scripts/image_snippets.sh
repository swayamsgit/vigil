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
echo "=== VIGIL: isolated run ==="
cd /system/vigil && ./launch --auto
echo "VIGIL: isolated exit=$?"
cat /dev/shmem/vigil-verdict.txt
echo "=== VIGIL: control run, isolation off ==="
cd /system/vigil && ./launch --auto --no-isolation
echo "VIGIL: control exit=$?"
cat /dev/shmem/vigil-verdict.txt
echo "=== VIGIL: stalled planner, isolation on ==="
cd /system/vigil && ./launch --auto --fault stall
echo "VIGIL: stall isolated exit=$?"
cat /dev/shmem/vigil-verdict.txt
echo "=== VIGIL: stalled planner, isolation off ==="
cd /system/vigil && ./launch --auto --no-isolation --fault stall
echo "VIGIL: stall control exit=$?"
cat /dev/shmem/vigil-verdict.txt
echo "=== VIGIL: done ==="
EOS

echo "snippets written to $SNIP"
cat "$SNIP/system_files.custom"
