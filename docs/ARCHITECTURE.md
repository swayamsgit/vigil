# Architecture

## The claim

A safety decision is worth exactly what the scheduler promises about when it
runs. QNX 8.0 discontinued the adaptive partitioning scheduler, so the promise
here is the oldest and strongest one QNX has: a `SCHED_FIFO` thread at a
higher priority runs whenever it is ready, and no thread below it can take the
CPU away, no matter how much it wants to.

Vigil is built so that promise is measurable. `launch --auto` runs the faults
with the safety loop at priority 60 and the CPU hog at 55. `launch --auto
--no-isolation` runs the identical code with the loop at 30, below the hog, and
repeats every fault.

On this guest both runs hold the 20 ms deadline. The isolated stops measured
2.44-13.91 ms and the unisolated stops 4.57-10.84 ms, and which condition is
faster changes between runs. The honest reading is that the starvation load is
polite: it yields for 100 microseconds every millisecond so that the console and
the interface keep running, and those windows are enough for a loop at priority
30 to meet a 20 ms deadline. A load that never yielded would stop the
unisolated loop outright, and would also stop the evidence being recorded.

## Domains

```
        safety loop (SCHED_FIFO 60)              everything else (20-55)
   +--------------------------------------+   +-----------------------------+
   |  plant        supervisor   watchdog  |   |  vision        loadgen      |
   |  200 Hz        100 Hz       40 ms     |   |  20 Hz         spinning     |
   |  prio 60      prio 60      prio 60   |   |  prio 20       prio 55      |
   +--------------------------------------+   +-----------------------------+
              ^                    ^                      |
              | devctl             | MsgSend              | MsgSend proposals
              |                    +----------------------+
              |                    |  envelope, freshness, identity
              +--------------------+
```

The load generator sits one priority below the loop. That is deliberate: the
hog is a real competitor for the CPU, it is scheduled first among everything
that is allowed to fail, and it still cannot displace the loop. In the control
run the gap closes and the measurement is the difference.

## The three independent guards

1. **The supervisor** judges every proposal and stops the machine on any
   violation, on a lost heartbeat, or when the kernel reports the vision
   connection dead.
2. **The plant's deadman** is inside the actuator driver. If no fresh command
   arrives for 60 ms it zeroes the actuator itself. It does not need the
   supervisor to be sane, or alive.
3. **The watchdog** holds its own authority with the plant. If the supervisor
   stops pulsing it for 40 ms, it commands the stop directly.

Any one of them is enough to stop the machine. They are in separate processes,
so one fault cannot take all three.

## Timing

| Number | Value | Why |
|---|---|---|
| Loop period | 10 ms | 100 Hz, fast enough to notice a 20 Hz heartbeat dying |
| Heartbeat | 50 ms | 20 Hz from the planner |
| Missed beats | 3 | 150 ms of silence means stopped, not slow |
| Proposal age | 100 ms | a stale command is a wrong command |
| Stop deadline | 20 ms | the number the verdict is measured against |
| Plant deadman | 60 ms | driver-side, independent of the loop |
| Watchdog silence | 40 ms | four missed loop periods |
| Watchdog check | 5 ms | well inside the window, and well inside the plant's 60 ms deadman behind it |

## What is measured

The plant timestamps the moment the supervisor decided (`trigger_ns`) and the
moment the actuator is actually commanded. The difference is the stop latency.
The supervisor reads it back and publishes it. `deadline_misses` counts stops
whose latency exceeded 20 ms. The verdict is `deadline_misses == 0` with at
least two stops performed.

Loop wake jitter is measured against the absolute deadline, not against the
previous wake, so a late wake is not averaged away.

## Faults

| Fault | What it proves |
|---|---|
| `kill -9 vision` | the kernel's disconnect pulse notices a dead client immediately |
| `--fault stall` | a heartbeat deadline notices a planner that is alive but useless |
| `--fault supervisor` | kill the safety loop under load and the watchdog still takes the actuator to zero, from a process that shares no state with it |
| `--fault rogue` | the envelope is enforced on the command, not on the intent: the planner asks for more than 1.0 m/s and the loop refuses it and stops |
| `--fault harsh` | a hog that never yields. Not in the matrix: it starves the console as well, so the run leaves no evidence. Kept as a switch |
| loadgen | the safety loop meets its deadline with four threads above it holding the CPU |
| `--no-isolation` | the same faults with the priority gap removed, for comparison |

The guest runs five conditions three times each and prints one `VIGIL-STOP` line
per stop. `scripts/runs.py` collects them into `runs.json`, and the CI gate
fails the build if any run missed its deadline or produced no stop at all.

The stalled-planner fault lands at T+13.3, three seconds after the starvation
starts, and the machine is held there for twelve seconds. A planner that goes quiet
on an idle machine proves nothing, because any scheduler notices it. The fault
only means something if the CPU is already taken when it arrives.
