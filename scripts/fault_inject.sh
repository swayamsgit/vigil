#!/bin/sh
# The three faults, by hand, in the guest:
#   scripts/fault_inject.sh kill     kill the vision process
#   scripts/fault_inject.sh stall    make it hang instead
#   scripts/fault_inject.sh starve N run N spinning threads above the safety loop
#   scripts/fault_inject.sh status   what the safety loop thinks right now
set -eu

case "${1:-status}" in
kill)
    pid=$(pidin -F '%p %n' 2>/dev/null | awk '$2=="vision"{print $1}')
    [ -n "$pid" ] || { echo "vision is not running"; exit 1; }
    echo "killing vision pid $pid"
    kill -9 "$pid"
    ;;
stall)
    ./vision --stall 0 --sweep 1.9 9 &
    ;;
starve)
    n="${2:-4}"
    echo "starting $n spinning threads at priority 55"
    ./loadgen --threads "$n" &
    ;;
status)
    ./telemetry --once
    ;;
*)
    echo "usage: $0 kill|stall|starve N|status" >&2
    exit 2
    ;;
esac
