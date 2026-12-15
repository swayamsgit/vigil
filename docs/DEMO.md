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
| 1:45 | The never-yielding load, priority gap removed | The loop is 11.9 s late to the same fault that it answered in 11.91 ms with the gap. Say those two numbers and nothing beyond them. |
| 2:00 | Kill the safety loop itself | The supervisor dies; the watchdog is the only thing left and the actuator still reaches zero. This is the second pair of authority, proven rather than asserted. |
| 2:15 | The ledger | Every stop from every run as a dot against the 20 ms deadline, drawn from `runs.json`. Point at the spread, not at one number. |
| 2:25 | The code, 15 seconds | `SCHED_FIFO` at 60, the disconnect pulse, the heartbeat deadline |
| 2:45 | Close | "The scheduler is what makes the check survive a starved CPU." |

## Recording notes

- Record the guest's serial console and the interface in the same frame where
  possible: the printed latency next to the stopped machine is the proof.
- Do not narrate numbers that are not on screen.
- The control run (`--no-isolation`) is the honest comparison. Keep it in, and
  keep what it actually shows.
- The starvation load yields for 100 microseconds every millisecond so the
  console and the interface survive. That is why the unisolated loop still
  meets its deadline under the ordinary matrix. Under the never-yielding load
  it does not, and that run is in the recording.
