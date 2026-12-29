# Fixed-array assignment patterns and selected rows

[patterns.sv](patterns.sv) isolates two ways a direct RTL path can disappear from a connectivity report. An assignment pattern can populate an unpacked array, and a selected row or slice can itself be the array bound to a child port. Modes 9, 10 and 12 separate the two operations.

Run here with Python 3.10 or later and Yosys with the Slang plugin.

```sh
python3 -B check_patterns.py /path/to/yosys
svlens conn patterns.sv --top top -GMODE=10 --format json -o out
```

[labels.csv](labels.csv) fixes 240 output bits across 15 modes. Each half lists eight tokens in **least significant bit first** order. `a6` means bit 6 of `top.ta.q`, `b0` means bit 0 of `top.tb.q`, and `0` or `1` is a constant. The two 12-bit producers and two 8-bit receivers define 60 ordered port pairs across the modes, with 29 present and 31 absent. The 204 data bits have one source each. The 36 constant bits have none.

| Modes | Coverage |
| --- | --- |
| 0–2 | Element assignments, equivalent positional patterns and a constant-only control |
| 3–6 | Reordered keys, default, explicit override and replicated words |
| 7–9 | Singleton arrays, packed concatenations, indexed part selects and nested patterns read by word |
| 10–12 | Selected rows, descending indices with reversed packed bounds and nested patterns bound by row |
| 13–14 | Fixed range selected directly at a port and via a continuous assignment |

The oracle follows Yosys buffers from each pin and both outputs back to independent inputs. It checks constant values too. Swapping words, changing a default, substituting a different row or selecting another slice must change the observed circuit. Reversal of the declared index range alone preserves positional order.

For Python regressions, `check_patterns.cases()` yields `(mode, name, expected)`. Pass the numeric string as `f"-GMODE={mode}"`. Each expected tuple is `(source, source_bit, dest, dest_bit)` with the top name included and width suffixes removed. Compare all direct mappings, including repetitions to distinct destination bits. Reject other sources at the labeled receivers. A constant-only mode yields an empty list.

## OpenTitan cross-check

[sites.csv](sites.csv) lists direct ranges in [OpenTitan revision ed044fc](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355). Each row maps `source_low + i` to `dest_low + i` for `0 <= i < width`. Supply a local checkout. The script verifies [source hashes](sources.sha256) and creates temporary RTL cuts. No third-party source is included here.

```sh
python3 -B check_sites.py /path/to/opentitan --yosys /path/to/yosys
python3 -B check_sites.py /path/to/opentitan --yosys /path/to/yosys \
    --svlens /path/to/svlens --report /path/to/top_earlgrey/connect_report.json --strict
```

Both comparison options are independent. `--svlens` runs the two small cuts. `--report` streams an existing Earlgrey report in the original svlens formatting. `--strict` fails on incomplete, extra or duplicated bit mappings within the named direct pairs. Other endpoint pairs, approximate dependencies and unrelated warnings from probe pins are outside this comparison.

* The timer cut keeps [rv_timer assignments](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/rv_timer/rtl/rv_timer.sv#L55-L64), the generated register type, the timer instance binding and the original `timer_core`. The register source is an independent 155-bit bus. Prescaler and step use singleton patterns. The comparison value uses a nested pattern followed by a row selection. Active and current time are direct controls. These five pairs contain 149 bits.
* [ibex_probe.sv](ibex_probe.sv) drives two independent 34-bit words into the original execution block. Its [ALU input](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/vendor/lowrisc_ibex/rtl/ibex_ex_block.sv#L87) retains the low 32 bits of each word. These two boundaries contain 132 bit correspondences. The chip report checks the main and shadow cores separately.

This checks port wiring before optimization. The Earlgrey [RV32BNone configuration](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/top_earlgrey/rtl/autogen/top_earlgrey.sv#L753-L756) sends this ALU pin to an [unused signal](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/vendor/lowrisc_ibex/rtl/ibex_alu.sv#L1171). A missing port connection in the report does not establish a functional defect. The full-chip inventory has nine positive pairs with 413 bit correspondences. Use the original 15 modes for negative controls.
