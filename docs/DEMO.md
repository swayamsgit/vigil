# Demo

A plan, not a recording. No video has been captured or edited.

## Shot list, under three minutes

| Time | Shot | What is on screen |
|---|---|---|
| 0:00 | The interface, machine running | An arm sweeping the rail, drawn in light. Servo shells beating off the wrist, the work envelope drawn around the reach, the storm of particles thickening with CPU load, the cycle counter climbing, `TRACKING` |
| 0:18 | One sentence of claim | "The safety loop runs above everything else on the box. Everything that can go wrong runs below it." |
| 0:30 | `kill -9 vision` | The arm freezes mid-stroke. The readout: `at 0.80 m/s - 3.37 ms after the decision`, deadline 20 ms. |
| 0:55 | Restart vision | The arm moves again |
| 1:05 | `loadgen --threads 4` | The storm thickens, load reads 100%, the loop keeps ticking |
| 1:25 | The planner goes quiet, starved | Still held. `13.91 ms` against a 20 ms deadline, with the arm frozen at 0.62 m/s. This is the whole entry in one shot. |
| 1:45 | Same faults, priority gap removed | The stop still lands inside the deadline: `10.84 ms`. Say that plainly. Do not imply the deadline breaks, because on this guest it does not. |
| 2:10 | The code, 15 seconds | `SCHED_FIFO` at 60, the disconnect pulse, the heartbeat deadline |
| 2:30 | Close | "The scheduler is what makes the check survive a starved CPU." |

## Recording notes

- Record the guest's serial console and the interface in the same frame where
  possible: the printed latency next to the stopped machine is the proof.
- Do not narrate numbers that are not on screen.
- The control run (`--no-isolation`) is the honest comparison. Keep it in, and
  keep what it actually shows.
- The starvation load yields for 100 microseconds every millisecond so the
  console and the interface survive. Say so if anyone asks why the unisolated
  loop still meets its deadline.
