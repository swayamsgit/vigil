# Vigil

A safety loop on QNX 8.0 that keeps its deadline while everything around it
dies. The loop runs `SCHED_FIFO` above every other process on the box; the
vision process that proposes motion runs below it. Kill the vision process, or
starve the CPU with spinning threads that outrank everything else, and the
machine still stops inside 20 ms.

The point is not that a program checks a value. The point is that the operating
system makes the check survive a starved CPU: four threads at priority 55 spin
and the machine still stops in single-digit milliseconds.

QNX 8.0 discontinued the adaptive partitioning scheduler, so the guarantee
comes from the fixed-priority scheduler itself: a thread at a higher priority
runs whenever it is ready, and nothing below it can take the CPU away.

The control run takes that priority gap away and keeps every fault. Under the
polite load the two conditions are hard to tell apart: the control loop still
meets the deadline. Under a load that never yields they separate completely.
With the gap, the loop woke 1,304 times where 1,240 were due and its worst stop
was 11.91 ms of 20. Without it, the same load left the loop 71 wakes out of
1,209, and the stop decision came 11.9 seconds after the fault. That is the
case the priority gap exists for, and it is measured on this guest rather than
argued.

## What runs

| Process | Priority | Job |
|---|---|---|---|
| `plant` | 60 FIFO | Resource manager at `/dev/vigil/plant`. 200 Hz machine model, actuator authority, own 60 ms deadman. |
| `supervisor` | 60 FIFO | The safety loop. 100 Hz absolute deadlines, envelope and freshness rules, stops the machine on any violation or loss of the planner. |
| `watchdog` | 60 FIFO | Independent stop authority if the supervisor goes silent for 40 ms. |
| `vision` | 20 FIFO | Sweeps the rail and proposes velocity from the machine state. Fault modes: rogue command, hung planner. |
| `loadgen` | 55 FIFO | Spinning threads just below the safety loop. The CPU starvation test. |
| `uiserver` | 20 FIFO | Serves the interface and the live telemetry as JSON. |
| `launch` | 63 FIFO | Sets the priorities, starts everything, runs the fault timeline, prints the verdict. |

Safety envelope: `|v| <= 1.0 m/s`, proposal age `<= 100 ms`, heartbeat 20 Hz
with three missed beats to a stop, stop deadline `20 ms`.

## What was actually measured

Five conditions, three repetitions each, one guest, one boot. The launcher
prints one `VIGIL-STOP` line for every stop it saw at the actuator, and
`scripts/runs.py` turns that console into `runs.json`: every run, every stop,
and the spread per condition. The table below is generated from that file, and
the interface plots the same numbers as dots on a 0-20 ms axis.

The gate in CI is the ledger itself: every run must have held its deadline and
must have produced a stop, so a good average cannot hide a miss.

Four paths are exercised: the planner dies (the kernel's disconnect pulse),
the planner stalls (the heartbeat deadline), the planner asks for a velocity
outside the envelope (the envelope rule), and the safety loop itself is killed
(the watchdog). Each is run with the priority gap and without it, three times.

<!-- ledger:start -->
| Condition | n | min | median | p95 | max |
|---|---|---|---|---|---|
| planner killed, priority isolated | 3 | 2.93 ms | 3.26 ms | 3.75 ms | 3.75 ms |
| planner killed, no isolation | 3 | 3.15 ms | 3.39 ms | 3.97 ms | 3.97 ms |
| planner stalled, priority isolated | 3 | 6.90 ms | 7.85 ms | 10.85 ms | 10.85 ms |
| planner stalled, no isolation | 3 | 7.82 ms | 10.78 ms | 13.85 ms | 13.85 ms |
| rogue command, priority isolated | 3 | 3.84 ms | 4.89 ms | 7.88 ms | 7.88 ms |
| rogue command, no isolation | 3 | 5.88 ms | 6.89 ms | 7.30 ms | 7.30 ms |
| safety loop killed, watchdog only | 3 | 2.35 ms | 3.05 ms | 4.13 ms | 4.13 ms |
| **all stops** | **24** | **2.35 ms** | **6.38 ms** | **10.85 ms** | **13.85 ms** |

Build `bc492b7`, run `49463008740`: 24 runs of the guest over the polite matrix, 24 stops at the actuator, every one of them inside the 20 ms deadline. The never-yielding runs are counted separately, above. The same numbers are published as `runs.json` next to the interface.

<!-- ledger:end -->

Every path measures the same thing: the moment the decision was made to the
moment the actuator is at zero. The watchdog's own 40 ms window happens before
its decision, so the kill run reports two numbers, the stop it made (decision
to zero) and the kill to zero, which is bounded by that window plus its 20 ms
check tick.

### The load the priority gap is for

The recorded runs use a hog that yields for 100 microseconds in every
millisecond, and that politeness is why the control run still meets its
deadline under the ordinary faults. A load that never yields is the case the
priority gap exists for, so the timeline now runs it as well: `--fault harsh`
with `loadgen --yield-us 0`, once with the gap and once without.

With the gap the loop woke 1,304 times where 1,240 were due in a 12.09 s
window, and its worst stop was 11.91 ms. With the gap removed the same load
left it 71 wakes of 1,209 and the stop decision came 11.9 seconds after the
fault. Both runs left a recording, so this case is measured now rather than
described, and the recording is the one published next to the interface.

### What the priority gap does buy

The stop latency does not separate the two conditions, but the loop's own wake
jitter does. Read from the published recording of this build, grouping frames
per run and taking each run's worst wake: median across the three runs, 23.31
ms isolated against 27.98 ms control for the kill fault, 22.90 against 28.41
for the stall, and 21.84 against 26.36 for the rogue command. Every pair runs
the same way, which is what a priority gap should look like: the loop is late
less often when nothing below it can take the CPU.

The numbers are noisy in a way the deadline is not. One isolated run recorded a
52.5 ms wake with 614 overruns while its neighbours sat near 22 ms, because the
guest itself is a process on a shared CI runner and the host preempts it
whenever it likes. That is stated here rather than averaged away, and it is the
reason the entry quotes a deadline it held 22 times instead of a jitter bound it
cannot promise.

The isolated and unisolated stop numbers change order between runs, so the
difference between the two conditions on this guest is noise. The watchdog
runs are the slowest of the three paths on purpose: the kill reached the
actuator at zero in 47.7 to 51.7 ms, of which 40 ms is the watchdog's own
window before it is allowed to decide, and the stop it then made took 4.01 to
5.00 ms. What the
isolation buys is the guarantee, not a better median, and the control run is
published next to it rather than behind it.

The starvation load is four threads at priority 55 that hold the CPU in short
bursts and yield for 100 microseconds between them. They have to yield, or the
serial console and the UI server would never run again and there would be no
log and no recording. That politeness is what lets the unisolated loop find a
CPU window inside its deadline. It is a real limit of this demonstration and it
is stated here rather than papered over.

## QNX features this actually uses

- **Fixed-priority preemptive scheduling** (`SCHED_FIFO` at 60, above the
  priority-55 spinner and the priority-20 planner): the loop is never
  descheduled by anything that is allowed to fail. The control run removes the
  gap and re-runs every fault; on this guest the deadline still holds there,
  which is reported as measured rather than assumed.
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
./launch --auto                    # the fault timeline, exits non-zero on a miss
./launch --auto --no-isolation      # the control run: same faults, no priority gap
./launch --auto --fault stall       # the planner stays alive and stops answering
./launch --auto --fault supervisor  # kill the safety loop; only the watchdog is left
./launch --auto --fault harsh       # killed while four threads hold the CPU, no yields
./launch --auto --fault recover     # stopped, refused, re-armed, then stopped again
./launch                            # interactive: kill things yourself
```

Interactive faults:

```sh
scripts/fault_inject.sh kill      # kill the vision process
scripts/fault_inject.sh stall     # a planner that is alive but stuck
scripts/fault_inject.sh starve 4  # four spinning threads above the safety loop
scripts/fault_inject.sh status    # what the loop thinks right now
```

## The way back: the operator

A loop that latches forever is safe and useless. The only way back would be a
restart, and nobody restarts a machine mid-job. A loop that clears its latch
because someone asked is worse, because the machine resumes with the fault
still there.

So the latch is cleared by an operator and checked by the loop. `vigilctl`
talks to the supervisor over the same message passing everything else uses:

```sh
vigilctl status            # what the loop knows, right now
vigilctl stop              # stop the machine
vigilctl arm "why"         # clear the latch, if the fault is gone
```

An arm is accepted only from the connection that registered as the operator,
only while the machine is stopped, and only when the loop can see a connected
planner that is heartbeating. The caller's reason is recorded; the caller's
word is not evidence. A re-arm puts the machine back under command at zero, not
back to the speed it was doing when it stopped.

The `recover` run in the matrix exercises the whole path and is judged on the
pair, not on the re-arm alone: the arm must be refused while the planner is
gone, accepted once it is back, proposals must be allowed again afterwards, and
the machine must still stop when the planner is killed a second time. A loop
that refuses everything fails that the same way a loop that accepts everything
would.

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

The pipeline in `.github/workflows/qnx.yml` boots one guest and runs the whole
matrix inside it, three times each: the planner killed, the planner stalled, a
rogue velocity and the starvation load, every one of them with the priority gap
and without it; the safety loop itself killed so that only the watchdog is
left; and the recovery path, stopped and re-armed and stopped again.

The gate is the ledger, not an average. Every isolated run must hold its
deadline and must have produced a stop, and the starvation run's control must
miss: if the priority gap ever stops being what meets the deadline, the build
fails. A compile error and every failing gate line are emitted as annotations
on the run page, so a red build explains itself without anyone signing in.

## Layout

```
include/vigil.h        protocol, envelope, timing budget, telemetry layout
src/plant.c            actuator and machine, resource manager, deadman
src/supervisor.c       the safety loop
src/watchdog.c         independent stop authority
src/vision.c           adaptive workload and fault modes
src/loadgen.c          CPU starvation
src/launch.c           partitions, timeline, verdict
src/vigilctl.c         the operator's interface: status, stop, arm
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
