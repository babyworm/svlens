# Grouped procedural assignments and bit dependencies

A control or data input can affect a receiver even when the expression has no positional bit copy. [gaps.sv](gaps.sv) reduces the TL-UL byte-enable pattern to a packed request. Moving the independent tag assignment into the block that handles the mask must preserve both outputs.

Run here with Python 3.10+ and Yosys with the Slang plugin. The oracle runs without svlens. Comparison and strict failure on mismatches are optional.

```sh
python3 -B check_gaps.py /path/to/yosys
python3 -B check_gaps.py /path/to/yosys --svlens /path/to/svlens --strict
svlens conn gaps.sv --top top -GMODE=1 --format json -o out
```

[labels.csv](labels.csv) lists source offsets for each scalar receiver. In `top.tx.q`, valid is bit 8, size is 7:6, upper is 5, mask is 4:1, and tag is 0. The receivers are `top.rx.d` and `top.other.d`. An empty field means that no bit of the source influences that pin.

| Modes | Expected behavior |
| --- | --- |
| 0, 1 | The split and grouped case statements have equal outputs for every request. Only `other` depends on tag. |
| 2, 3 | Valid gates a reduction of all four lanes or of a selected half. Size is unused. |
| 4, 5 | A guarded single bit and an unguarded reduction isolate control and data dependencies. |
| 6, 7 | Valid gates both outputs in mode 6. In mode 7 the main receiver is tied low and the tag still passes. |

`check_gaps.cases()` yields `(mode, name, expected)`, where each expected item is `(source, source_bit, dest, 0)` without width suffixes. Across the eight modes there are 15 connected port pairs and one absent pair. The 144 bit-to-pin labels comprise 45 positive and 99 negative cases.

The Yosys check compares two copies of the circuit. It flips one bit at a time and asks whether any assignment of the remaining bits changes the observed receiver pin. A witness establishes dependence. An unsatisfiable difference establishes independence for the two-state model. The script also proves the producer wiring and mode 0/1 equivalence, then checks that mutations to the size selector, mask, tag and tied output change the results.

## GPIO cross-check

Use a local [OpenTitan checkout at ed044fc](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355). [check_gpio.py](check_gpio.py) checks [source hashes](sources.sha256), stages unmodified modules in a temporary directory and probes two distinct receivers. The full chip is never elaborated. `--report` streams an existing Earlgrey report in the original svlens JSON layout. `--svlens` runs the isolated error checker only.

```sh
python3 -B check_gpio.py /path/to/opentitan --yosys /path/to/yosys
python3 -B check_gpio.py /path/to/opentitan --yosys /path/to/yosys \
    --svlens /path/to/svlens --report /path/to/top_earlgrey/connect_report.json
```

* [tlul_err.sv, lines 57–88](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_err.sv#L57-L88) uses valid and size to select alignment and mask checks. At `err_o`, 14 of the 107 input bits matter. A full data write with valid set, address 0x3c, size 2 and mask 0xf passes this checker. Flipping valid, either size bit or any one mask bit changes its result.
* At `top_earlgrey.u_gpio.u_reg.u_ctrl_en_input_filter.we`, 51 bits of `top_earlgrey.u_xbar_peri.tl_gpio_o[106:0]` matter on the first request after reset. The [register block](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/gpio/rtl/gpio_reg_top.sv#L687) also uses address decode and bus parity checks. These introduce 30 more address bits and seven command check bits. The complete register block runs with `devmode_i=1`, hardware readback zero, and the bus zero while reset is asserted. The enclosing connections are in `top_earlgrey.sv` lines 1214 and 2754, and `gpio.sv` lines 166–177.

Both comparisons count the union of explicit `source_bits` and `selector_bits` at a scalar pin. They distinguish a missing pair, an existing pair with incomplete evidence, and a constant receiver. Unspecified source bits give no bit-level credit. `--strict` checks pair presence and the set of explicit offsets. It does not grade duplicate rows or how svlens classifies data and control.

These are local functional dependencies. Inputs at the peripheral boundary are free, including malformed requests. The check makes no claim about reachable software transactions, protocol violations or all-cycle independence. A reported bit-flow gap can be harmless, and a missing dependency can occur without a reported gap.
