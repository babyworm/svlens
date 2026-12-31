# GPIO register address decode

This fixture isolates the register select inside an OpenTitan GPIO write. The adapter exposes only a six-bit register offset. Its bottom two bits are tied low, so the decoder sees exactly four variable bits, address `[5:2]` or request `[63:60]`. Upper address bits `[31:6]` cannot reach the register select by this path. They can still affect the complete write enable through a separate bus check.

Run here using Python 3.10+ and Yosys with the Slang plugin. The optional svlens comparison can fail on missing or extra pair and bit evidence with `--strict`.

```sh
python3 -B check_decode.py /path/to/yosys
python3 -B check_decode.py /path/to/yosys --checkout /path/to/opentitan --svlens /path/to/svlens --strict
svlens conn decode.sv --top top -GMODE=3 --format json -o out
```

## Reduced cases

[labels.csv](labels.csv) lists the bits of `top.tx.q[106:0]` that can affect `top.rx.d`. The 32-bit address occupies bits 89 through 58. In [decode.sv](decode.sv), each mode has 107 input bits and one scalar receiver. Across the eight modes, seven port pairs are present and one is absent. There are 23 positive and 833 negative bit labels.

| Modes | Check |
| --- | --- |
| 0–2 | A continuous comparison, a constant-index write after clearing the vector and a loop over a register bank have identical select outputs. |
| 3 | A page comparison on address `[6:5]` adds one new bit and shares address `[5]` with the register select. The pair can survive even if bits 60–62 disappear. |
| 4–5 | Only the page path survives. The register comparison writes a neighboring bit or is overwritten by zero. Only bits 63 and 64 may reach the receiver. |
| 6–7 | A neighboring write alone leaves the receiver tied low. Separate comparisons on two disjoint address slices must stay separate. |

`check_decode.cases()` returns `(mode, name, expected)` with numeric mode strings. Items in `expected` are `(source, source_bit, dest, 0)` with port widths omitted. The comparison uses the union of explicit data and selector bits for this pair. A shared bit counts once. The intermediate `u.addr_o` port is outside the score.

The [shared SAT helper](../gaps/check_gaps.py) compares two instances after flipping a single request bit. A witness proves that the select can differ. An unsatisfiable difference proves independence under two-state combinational semantics. The script also verifies the request and word-alignment wiring, proves equivalence to mode 0 for modes 1 and 2, and checks four mutations to overlapping, overwritten and neighboring assignments.

## Original decoder

`--checkout` verifies the [pinned source hashes](../gaps/sources.sha256) in a local [OpenTitan checkout](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355). It takes the [adapter alignment](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_adapter_reg.sv#L64-L68) and [all 16 explicit comparisons](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/gpio/rtl/gpio_reg_top.sv#L581-L600) directly from the source into a temporary wrapper. The separate oracle proves `addr_hit[15] == (bus[63:60] == 4'hf)` for every input and verifies four dependencies and 103 exclusions.

This cut stops at the select for offset 0x3c. Transaction validity, byte enables, error handling, reset and the final `.we` gate are outside its scope. See [the GPIO write-enable oracle](../gaps/README.md) for the larger circuit. Input labels are independent of svlens output.
