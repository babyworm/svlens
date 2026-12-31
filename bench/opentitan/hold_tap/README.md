# Earlgrey reset paths into JTAG and DMI registers

The reset FF reaches the asynchronous reset cone of each receiver.
At a fixed receiver edge there is no combinational path from that FF
to D or to the clock pin when all other state is held equal.
This result leaves reset timing and asynchronous effects on Q open.

Use the [OpenTitan setup](../README.md) to fetch revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355` and generate the Earlgrey
filelist. From the repository root run

```sh
python3 -B bench/opentitan/hold_tap/test_tap.py
python3 -B bench/opentitan/hold_tap/tap.py > tap-reference.json
python3 -B bench/opentitan/hold_tap/tap.py --full > tap-full.json
```

To check the svlens result, append `--report path/to/cdc_report.json`
to the last command. Use the [declarations-only baseline](../cdc_audit/top-earlgrey-window.md).
The extractor builds every reference before opening the report. Each pair
must have one hold check with `async_control_cut`, an open hold and an
unchanged violation. A missing or duplicate check fails the comparison.

The default output covers the two TAP state registers. The full output
covers 26 pairs, including both original entries. Each of the debug and
lifecycle instances has five DMI and eight TAP registers, 166 bits in
all. Their names and widths come from `dmi_jtag.sv` and
`dmi_jtag_tap.sv`. The checker reassembles all eight parts of the
packed `dtmcs_q` before checking its data inputs and reset values.

Both extractions need Yosys with the slang plugin (tested on 0.72+34).
Pass an absolute path with `--yosys` if needed. It checks the hashes of
the [reviewed files](sources.sha256) and flattens the full SoC without a
CDC report.

## Proof boundary

Fix the other inputs and give every other FF and each memory word an
arbitrary, common pre-edge value. Trace each D bit backwards through combinational
drivers, stopping at FF outputs. A packed JTAG buffer or mux connects
only corresponding lanes, and a mux also depends on its select. The
other supported combinational cells include all inputs conservatively.
An unrecognized driver fails the check.

The DMI response FIFO has a clocked write port and an asynchronous read.
The checker verifies this shape before treating storage as fixed. It
follows the read address and controls. A simultaneous write or reset
changing other state falls outside this common-prestate comparison.

The tests put a reset copy on each mux input, including the select, on
the clock, and on a memory read address. They reject missing reset
dependencies, mixed controls across register lanes and unsupported
memory ports.

## Clock and reset controls

In `dmi_jtag_tap.sv`, `p_tap_fsm` computes D from state and TMS.
`p_regs` samples on rising TCK. Active-low TRST asynchronously selects
`RunTestIdle` (1). The checker verifies the clock, reset pin, polarity,
and reset value for both instances. The receiver muxes in `rv_dm.sv`
and `lc_ctrl.sv` select their local `clk_i` and `scan_rst_ni` in scan mode.
The output field `clock` names that upstream clock mux. For `td_o` and
`tdo_oe_o`, the checker follows the actual pin `tck_n` through the
scan-selectable inversion to the mux. Other receivers use `tck_i`.

The source is in the structural fan-in of both TRST pins, outside both
clock cones at fixed FF outputs. Fan-in alone does not show that scan
mux settings can propagate a change. The source also feeds the
asynchronous reset of `tap_strap_q` in `pinmux_strap_sampling.sv`.
Those straps steer TMS and TCK. Allowing an asynchronous reset to
change the strap state or TAP state between observations breaks the
common-state premise. Reset-domain crossings, clock glitches, recovery
and removal timing require separate checks.
