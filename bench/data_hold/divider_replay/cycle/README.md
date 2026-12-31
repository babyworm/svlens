# Divider cycles and missing edges

A repeated driver state only rules out a requested rise if **no such
rise occurred within that cycle**. Compare the phase and divider level
together, starting at reset or just after the last requested edge.

[Five RTL cases](cycle.sv) share a rising-edge crossing from
`cycle_driver.payload` to `cycle_driver.stage1`. The parent clock `p`
and source clock `s` are independent. Assert the active-low reset once
before clocking and leave it inactive afterwards. These labels require
that reset history. A declaration in [mode.sgdc](mode.sgdc) alone
cannot establish it.

## Labels

In [expected.csv](expected.csv), P0 is the released state and P1 through
P9 are settled observations after each parent rise. Each digit in
`phase` and `div` gives one observation. `repeat_from` identifies the
first state revisited after `period` parent rises. `rises` lists all
divider rises, including pulses between observations. `loads` lists the
rises enabled to sample payload into FF1. A dash means none.

* `CYCLE` wraps from phase 2 to 0. It misses the phase 3 trigger and
  returns to the initial state on P3.
* `PREFIX` visits 0 once, then cycles through 1, 2 and 3. The phase 4
  trigger is unreachable. The first repeat is P1 on P4.
* `LATE` toggles on phase 2. The output holds for two parent rises,
  rises on P3 and P9 and falls on P6. The complete period is six.
* `ONCE` rises on P1. This arms FF1, which requires a second rise to load
  data. The driver repeats its P1 state on P4 with the output still high.
* `REASSERT` uses the local release FF as the phase. At P2, the divider
  samples the previous release value, rises and clears asynchronously
  within the same time slot. FF1 loads 1 even as the driver returns to
  its initial state. The settled divider level alone hides this event.

## Verify

Use Python 3.10+, Icarus Verilog, vvp, Yosys and SBY with ABC PDR.
Run from the repository root. Repeating the command replaces the generated
logs, traces and proof work in the selected output directory.

```sh
b=bench/data_hold/divider_replay/cycle
python3 -B -m unittest discover -s "$b" -v
python3 -B "$b/check_cycle.py" --output build/cycle-oracle
```

[Icarus](replay.sv) drives payload to 1 before P1 and 3 after P3. The
checker compares all ten samples per case, including the event counter
and both receiver words. Inspect `rtl.log` and `rtl.vcd` for each case.
For `REASSERT`, use the event counter to observe same-time rises.

For the four synchronous drivers, a 26-step Yosys SAT cover reaches
P9 with payload 3 and the labeled receiver values. ABC PDR checks the
driver sequence indefinitely under the stated reset, plus zero receiver
values before the first enabled load or forever when no load occurs.
See `cover.vcd`, `formal.sv` and `proof.log`. The settled formal model
cannot validate the same-time pulse in `REASSERT`, so this case uses
RTL event simulation alone. No label asserts a physical pulse width
or a general data-hold proof.

For a separate svlens run, replace `CYCLE` with any `define` from the CSV.

```sh
build-release/svlens cdc --top cycle_driver -D CYCLE "$b/cycle.sv" \
    --sgdc "$b/mode.sgdc" --data-hold-direct cycle_driver.stage1 \
    --data-hold-depth 10 --format json -o build/cycle-report
```
