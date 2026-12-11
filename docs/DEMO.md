# Demo

## Shot list, under three minutes

| Time | Shot | What is on screen |
|---|---|---|
| 0:00 | The interface, machine running | The bulkhead turning, the shaft tracking, the loop counter climbing, "HOLDING" |
| 0:18 | One sentence of claim | "The safety loop has its own partition with a guaranteed budget. Everything that can go wrong lives outside it." |
| 0:30 | `kill -9 vision` | The blades hold. The stop bar drops. `STOP reason=vision-died latency=4.62 ms deadline=20 ms HELD` |
| 0:55 | Restart vision | The bar lifts, the shaft moves again |
| 1:05 | `loadgen --threads 4` | Load rotor spins up, amber floods the bore, the readings show 90%+ load, the loop keeps ticking |
| 1:25 | `kill -9 vision` again, starved | Still held. Latency printed. This is the whole entry in one shot. |
| 1:45 | Same faults, partitions off | The machine keeps moving. The stop arrives seconds late. "MISSED" |
| 2:10 | The code, 15 seconds | `SCHED_APS_CREATE_PARTITION`, the disconnect pulse, the deadline |
| 2:30 | Close | "The scheduler is the safety mechanism. That is what a real-time OS is for." |

## Recording notes

- Record the guest's serial console and the interface in the same frame where
  possible: the printed latency next to the stopped machine is the proof.
- Do not narrate numbers that are not on screen.
- The control run (`--no-partitions`) is the honest comparison. Keep it in.
