# Vigil

A safety loop on QNX 8.0 that keeps its deadline while everything around it
dies. The loop runs `SCHED_FIFO` above every other process on the box; the
vision process that proposes motion runs below it. Kill the vision process, or
starve the CPU with spinning threads that outrank everything else, and the
machine still stops inside 20 ms.

The point is not that a program checks a value. The point is that the operating
system makes the check survive a starved CPU. The demo proves it by taking the
isolation away: the control run puts the CPU hog at the same priority as the
safety loop, and the deadline breaks. Same code, same faults, one scheduler
priority apart.

QNX 8.0 discontinued the adaptive partitioning scheduler, so the guarantee
comes from the fixed-priority scheduler itself: a thread at a higher priority
runs whenever it is ready, and nothing below it can take the CPU away.

## What runs

| Process | Priority | Job |
|---|---|---|---|
| `plant` | 60 FIFO | Resource manager at `/dev/vigil/plant`. 200 Hz machine model, actuator authority, own 60 ms deadman. |
| `supervisor` | 60 FIFO | The safety loop. 100 Hz absolute deadlines, envelope and freshness rules, stops the machine on any violation or loss of the planner. |
| `watchdog` | 60 FIFO | Independent stop authority if the supervisor goes silent for 40 ms. |
| `vision` | 20 FIFO | Proposes velocity from the machine state. Fault modes: rogue command, hung planner. |
| `loadgen` | 55 FIFO | Spinning threads just below the safety loop. The CPU starvation test. |
| `uiserver` | 20 FIFO | Serves the interface and the live telemetry as JSON. |
| `launch` | 63 FIFO | Sets the priorities, starts everything, runs the fault timeline, prints the verdict. |

Safety envelope: `|v| <= 1.0 m/s`, proposal age `<= 100 ms`, heartbeat 20 Hz
with three missed beats to a stop, stop deadline `20 ms`.

## QNX features this actually uses

- **Fixed-priority preemptive scheduling** (`SCHED_FIFO` at 60, above the
  priority-55 spinner and the priority-20 planner): the loop is never
  descheduled by anything that is allowed to fail. The control run removes the
  gap and the deadline breaks, which is the measurement.
- **Message passing** (`MsgSend`/`MsgReceive`/`MsgReply`): every command is a
  proposal from a client to the safety loop, judged before it reaches the
  actuator.
- **Connection death detection** (`_NTO_CHF_DISCONNECT`, `_PULSE_CODE_DISCONNECT`):
  the kernel tells the safety loop when the vision connection dies. No polling
  needed to notice a process that is gone.
- **Thread-local timeouts** (`TimerTimeout` with `_NTO_TIMEOUT_RECEIVE`): the
  loop wakes on an absolute deadline, so a late wake is a late wake rather than
  a longer period.
- **A resource manager** (`resmgr_attach`, `io_devctl`) with `devctl` commands
  and per-connection authority: the plant refuses actuator commands from any
  process that has not registered as the supervisor.
- **Fixed-priority scheduling** (`SCHED_FIFO`): the safety threads sit below the
  load generator on purpose, which is what makes the starvation test honest.

## Build

Requires QNX SDP 8.0 for an x86_64 Linux host (QNX Everywhere, non-commercial)
and the QEMU quickstart target image.

```sh
source ~/qnx800/qnxsdp-env.sh
make
```

## Run it in the guest

```sh
cd /vigil
./launch --auto          # the fault timeline, exits non-zero if a deadline misses
./launch --auto --no-partitions   # the control run: same faults, no partitions
./launch                 # interactive: kill things yourself
```

Interactive faults:

```sh
scripts/fault_inject.sh kill      # kill the vision process
scripts/fault_inject.sh stall     # a planner that is alive but stuck
scripts/fault_inject.sh starve 4  # four spinning threads above the safety loop
scripts/fault_inject.sh status    # what the loop thinks right now
```

The interface is live at `http://<guest>:8080/`. It reads the safety loop's own
shared memory; there is no mock data in it.

## Evidence

`launch --auto` prints, on the serial console and in the log:

```
STOP  reason=vision-died      latency=  4.62 ms  deadline=20 ms  HELD
STOP  reason=vision-died      latency=  6.11 ms  deadline=20 ms  HELD
=== verdict =================================================
stops                 2
stop deadline         20 ms
worst stop latency    6.11 ms
deadline misses       0
RESULT: HELD - every stop landed inside the deadline
```

The pipeline in `.github/workflows/qnx.yml` runs exactly that, twice: once with
partitions and once without. The partitioned run must pass; the control run is
kept in the artefacts to show what the same faults do without the partition.

## Layout

```
include/vigil.h        protocol, envelope, timing budget, telemetry layout
src/plant.c            actuator and machine, resource manager, deadman
src/supervisor.c       the safety loop
src/watchdog.c         independent stop authority
src/vision.c           adaptive workload and fault modes
src/loadgen.c          CPU starvation
src/launch.c           partitions, timeline, verdict
src/telemetry.c        live counters
src/uiserver.c         HTTP, JSON, the interface
ui/index.html          the interface
scripts/               qemu boot, fault injection
```

No QNX binaries are committed here. The build produces them; the image script
puts them in a guest.

## Licence

MIT for this repository's code. QNX SDP 8.0 itself is under the QNX
Development Licence (non-commercial) from QNX Everywhere and is not
redistributed here.
