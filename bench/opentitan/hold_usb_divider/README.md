# USB data-hold replay through an IO/4 clock

The first rising edge of this reset divider takes two rising IO edges.
A single IO edge leaves the receiver unchanged. Every later rising
divider edge takes four more IO edges. The checks below distinguish a
replayed free-clock order from a transfer with an earlier receiver sample.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog and vvp
on PATH. The existing [USB startup RTL](../hold_usb_startup/usb_startup.sv)
is sufficient. Use a fresh output folder.

```sh
bench=bench/opentitan/hold_usb_divider
export SVLENS="$PWD/build-release/svlens"
python3 -B "$bench/replay.py" --svlens "$SVLENS" --output build/usb-divider
python3 -B -m unittest discover -s "$bench" -v
```

Add `--require-generated` to require a verified logical VCD from each
divided-clock run. The integration test always enables this option.
The checker derives the parent count from the RTL reset phase, checks
the side, clock names, polarities, reset, state width and folded gates
in JSON, then compares each step with the VCD `parent_edges` field.
A corrupted count in either file fails the check. Without the option, the checker also accepts `unproven` with
an `internal_clock` stop, no trace and no waveform. It then explicitly
labels the input VCD as `effective` in `results.csv`. A successful replay
of that cut leaves the divided-clock tool result unproven.

[The wrapper](usb_divider.sv) adds a reset divider with zero, one or two
low-phase latch gates before the existing two-stage receiver. Test bypass
and step-down are absent. The gates share one enable. The harness runs
svlens with the divider present and with `EFFECTIVE`, where the IO input
directly drives the divider output. It requests the direct capture
diagnostic for the ungated copy. The ungated effective-clock run supplies
a separate periodic VCD used as the continuous reference for all gate
counts. The marker order in a svlens VCD uses S for the USB source and D
for the receiving clock. Logical timestamps do not give physical periods.

[The checker](replay.py) reads each logical VCD at the input setup and
event ticks, checks the JSON capture window, and completes unspecified
USB inputs with zero. Open gates use an enable of one. It checks every
recorded USB register bit against the independent Icarus execution.
[The testbench](rtl_replay.sv) drives only resets, inputs and the two
primary clocks. Icarus always instantiates the real RTL divider. The
checker verifies reset state, every parent and leaf rising edge, every
USB sample, both receiving stages and the times of their changes.

## Bounded results

Both active-low asynchronous resets assert at 1 ns and release at 8 ns.
USB starts at 12 ns with period 20.833333 ns. Continuous IO starts at
15 ns with period 10.416666 ns. Four IO periods are 41.666664 ns,
2 fs shorter than the effective 41.666666 ns SGDC period. The measured
edge order agrees through this window. The check does not extrapolate
the phase relationship.

With six initial VBUS highs, the source changes from 000 to 001 on USB
edge 9 at 178.666664 ns. For the two successful schedules FF1 changes at
192.083322 ns and FF2 at 233.749986 ns. [Labels](expected.csv) use fs
and list the observed edge prefix through the FF1 target time.

| Mode | Parent or input condition | Observed result |
| --- | --- | --- |
| one_edge | Only the target parent edge | No receiver edge |
| expanded | First IO edge at 181.666656 ns | Nine USB edges before the first capture |
| continuous | IO runs from 15 ns | Four preceding captures, last at 150.416658 ns |
| short | Continuous IO with five VBUS highs | No source or receiver change |
| closed | Gates disabled, one or two gates present | Source changes with no receiver edge |

The first three modes and the short control run for all gate counts.
Two closed controls bring the total to 14. A delayed IO start models a
free-clock witness. Continuous IO has the same final values but a
different prefix. The continuous and short runs use the existing
[early USU labels](../hold_usb_startup/expected.csv). To reproduce their
independent bounded proofs with Yosys, run

```sh
python3 -B bench/opentitan/hold_usb_startup/startup.py --output build/usb-startup
```

Inspect `gates2/expanded/rtl.vcd`, `gates2/continuous/rtl.vcd` and the
corresponding `vvp.log` files. Tool waves are separate under
`gates2/effective/waves` or `gates2/divided/waves` when emitted.
These observations concern the local startup reduction. Chip startup,
clock availability, metastability and consumer failures remain outside
the check. For the original clock controls see
[the gate replay](../hold_gate_replay/README.md).

The startup RTL retains its lowRISC copyright and Apache-2.0 notice from
OpenTitan revision ed044fc9760bdf9fc075d0015ba1db07fa075355. These
additional wrapper and test files use the repository MIT license.
Icarus Verilog and vvp run as external GPL-2.0-or-later tools.
No tool sources, executables or compiled simulations are distributed here.
