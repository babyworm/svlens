# Earlgrey retention across wake and sleep re-entry

With pinmux reset released and `pwrmgr_aon_low_power=0`, the 142 data
and output-enable bits hold arbitrary prior values at every pinmux edge.
A new sleep request can change all four banks.

## Replay

Prepare the [Earlgrey filelist](../README.md) for OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355` and put Yosys with Slang
on PATH. Run from the repository root.

```sh
b=bench/opentitan/hold_pinmux_retention
python3 -B "$b/pinmux.py" --output build/pinmux-warm
python3 -B "$b/test_pinmux.py" -v
(cd build/pinmux-warm && yosys -Q -s prove.ys)
```

The [extractor](pinmux.py) checks [RTL hashes](sources.sha256) and
elaborates the pinned top. Optional `--net PATH` accepts a trusted Slang
JSON netlist flattened from the same filelist. Preserve lowRISC
attribution and licenses with redistributed netlists.

## What is checked

The extractor follows the buffer chain from
`u_pwrmgr_aon.i_fsm.low_power_o` through `u_pwrmgr_aon.low_power_o` and
`pwrmgr_aon_low_power` to `u_pinmux_aon.sleep_en_i`. It checks each
actual FF's clock, active-low asynchronous reset and reset value.
The [bank inventory](expected.csv) maps the 47 MIO and 24 DIO pads
to the bit offsets used in the witness.

The [local active-edge test](../hold_active/README.md) leaves retention
D inputs free. Here the [miter](miter.sv) uses the actual D logic,
including each pad's sleep-mode decoder, enable and feedback mux.
The live pad signals, CSR outputs and prior state are free in the proofs.
SAT verifies both an active edge and a continued sleep edge with the
previous sleep bit already high.

For the negative control, `reentry.json` starts with sleep history high,
all 142 stored bits high, every sleep enable high and mode 2 (high-Z).
The first edge with low power deasserted preserves every bit and clears
the sleep history. The next edge with low power asserted clears all 142
bits. The `-falsify` query must find this counterexample.

These checks cover receiver banks independently of any CDC report.
The [active profile comparison](../cdc_audit/top-earlgrey-active.md)
reported 90 changed pairs sharing three of these banks. The local
witness leaves software configuration history and whole-chip
reachability open. It makes no claim about clock timing or reset release.
