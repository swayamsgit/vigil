#!/bin/sh
# Boot the QNX guest headless with a serial log we can read afterwards.
#   scripts/run_qemu.sh /path/to/qnx800/images/qemu/qemu
set -eu

IMG="${1:-$HOME/qnx800/images/qemu/qemu}"
LOG="${2:-/tmp/vigil-serial.log}"

cd "$IMG"
echo "booting $IMG, serial -> $LOG"
exec qemu-system-x86_64 \
    -snapshot -cpu max -smp 2 -m 4G -accel tcg,thread=multi \
    -kernel ifs.bin -drive file=disk-qemu.vmdk,if=ide \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 \
    -device virtio-net-pci,netdev=net0 \
    -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
    -display none -vga none -serial "file:$LOG" < /dev/null
