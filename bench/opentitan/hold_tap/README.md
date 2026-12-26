# Earlgrey reset and the two JTAG TAP state registers

The label is **no combinational path to D at a fixed receiver edge** for
the two register pairs emitted by `tap.py`. It says nothing about a reset
changing Q asynchronously, enabling the clock, or disrupting sampling.

Use the [OpenTitan setup](../README.md) to fetch revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355` and generate the Earlgrey
filelist. From the repository root run

```sh
python3 -B bench/opentitan/hold_tap/test_tap.py
python3 -B bench/opentitan/hold_tap/tap.py > tap-reference.json
```

The second command needs Yosys with the slang plugin (tested on 0.72+34).
Pass an absolute path with `--yosys` if needed. It checks the hashes of
the [reviewed files](sources.sha256) and flattens the full SoC without a
CDC report.

## Proof boundary

Fix the other inputs and give every other FF an arbitrary, common
pre-edge Q value. Trace each state D bit backwards through combinational
drivers, stopping at FF outputs. A packed JTAG buffer or mux connects
only corresponding lanes, and a mux also depends on its select. The
other supported combinational cells include all inputs conservatively.
An unrecognized driver fails the check.

Neither D cone contains the source reset FF. Even if each use of that
reset independently takes a different value, no such use feeds D. This
is a structural proof for one edge. The tests put a reset copy on each
mux input, including the select, to ensure the check can detect a path.

## Clock and reset controls

In `dmi_jtag_tap.sv`, `p_tap_fsm` computes D from state and TMS.
`p_regs` samples on rising TCK. Active-low TRST asynchronously selects
`RunTestIdle` (1). The checker verifies the clock, reset pin, polarity,
and reset value for both instances. The receiver muxes in `rv_dm.sv`
and `lc_ctrl.sv` select their local `clk_i` and `scan_rst_ni` in scan mode.

The source is in the structural fan-in of both TRST pins, outside both
clock cones at fixed FF outputs. Fan-in alone does not show that scan
mux settings can propagate a change. The source also feeds the
asynchronous reset of `tap_strap_q` in `pinmux_strap_sampling.sv`.
Those straps steer TMS and TCK. Allowing an asynchronous reset to
change the strap state or TAP state between observations breaks the
common-state premise. Reset-domain crossings, clock glitches, recovery
and removal timing require separate checks.
