# The timer interrupt can rise without software writes

This reduced source-side example uses the pinned Earlgrey RTL at
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. It connects the upstream
`timer_core`, `prim_subreg` and `prim_intr_hw` with the timer active,
prescaler zero, step one and compare value one. The pending bit uses W1C
as in `rv_timer_reg_top.sv` lines 360–385. The interrupt test and compare
update pulses stay low, so the wiring in `rv_timer.sv` lines 68–91 reduces
to the direct pending-bit update in [timer.sv](timer.sv). The two 32-bit
time registers share one tick and are represented by one 64-bit register.

Run from the repository root after preparing the [pinned checkout](../README.md).
Use Bash and Yosys with Slang.

```bash
bash bench/opentitan/hold_timer/run.sh build/timer-hold
python3 -B bench/opentitan/hold_timer/test_timer.py
```

With reset inactive, initial stored values zero and interrupt enable
high, the SAT trace in `build/timer-hold/timer.vcd` shows expiration at
step 2, pending at step 3 and interrupt assertion at step 4. The first
three steps must have a low interrupt. Disabling interrupts keeps it low
through all four steps. Each step is a sampled state in a single-clock
SAT model. The displayed clock input does not represent physical time.

The witness refutes a constant-output assumption during a write-free
interval. Configuration is supplied at the register boundary. This
experiment establishes neither a boot sequence nor a failing capture.
The [Ibex experiment](../hold_ibex/README.md) checks a separate local
receiver path and documents the clock-enable dependency.
