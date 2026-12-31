# Floating inputs through bitwise logic

[masked.sv](masked.sv) contains 20 receivers. By default, the high four lanes of two wires float. Setting `Repair=1` drives just these lanes. A constant mask can block a missing driver, and a logical shift can move the affected bits.

In [labels.json](labels.json), `gaps` lists receiver bit ordinals, counted from the least significant bit. A missing driver causes X or Z in the original circuit and resolves to 0 or 1 after repair. The literal X control stays unknown after repair. Each entry in `floating` names the source bit for the corresponding entry in `gaps`. In `tx_msb_first`, the first character refers to receiver bit 7. Each digit identifies the bit of `tx.q` that can influence the result. A dash means no dependence on `tx.q`.

Run `python3 check_oracle.py` with Icarus Verilog and `vvp` on PATH. The four-state oracle compares both circuits for all 256 combinations of `d` and `side` and toggles every bit of `d` to check influence. It then drives each floating source bit separately to check the source labels. It does not invoke svlens.

Run `svlens conn masked.sv --top masked_inputs --format json -o out` to check the original circuit and add `-GRepair=1` for the repaired version. The expected counts are 12 and 0 `UNDRIVEN_INPUT` errors. Connections through logic are approximate, even when the affected positions are known. `tests/test_conn_origins.py` checks the errors, positions and dependencies without a simulator.

For a separate differential check, run `python3 check_matrix.py /path/to/svlens` with Icarus on PATH. It generates 8,960 four-bit cases from 16 drive patterns, both declaration directions, direct and relayed inputs, and 140 expressions. The expressions cover all 16 masks for AND, OR, XOR and XNOR in both operand orders, plus logical shifts by 0 through 5 in both directions. All operands have known values except the unconnected wire bits, so an X or Z at the receiver identifies a gap. Icarus produces 7,032 positives and 1,928 controls. These combinations share the same small circuit and measure only this family of expressions.
