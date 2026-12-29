# Fixed-size unpacked array connections

[arrays.sv](arrays.sv) contains 16 original cases. Eight wires test overlapping drivers and eight child input pins test missing drivers. Each group has four positive cases and four controls. The 12 producer outputs also define 12 direct paths to the input pins. A partially driven input must retain the path from its driven word.

In [labels.json](labels.json), paths are relative to the named top. `order` lists the left and right indices of each two-word unpacked declaration. `overlap`, `gaps` and each `sources` destination span are inclusive `[low, high]` offsets into the flattened signal. Null indicates a control. The rightmost word contains offset zero, with bit zero of that word at its packed right bound. `element` names the affected wire or formal input word in RTL coordinates. For example, actual `shifted[5]` connects to formal `offset.d[1]`. Its missing upper bits have offsets 2 and 3.

Run from this directory with Python 3.10 or later, Icarus Verilog and `vvp` on PATH.

```sh
python3 check_oracle.py
svlens conn arrays.sv --top top --format json -o out
```

The [direction cases](directions/README.md) check opposite ranges, aliases and
nested ports against an independent netlist. The [Earlgrey inventory](../opentitan/array_paths/README.md)
checks direct copies across USB and crossbar ports on the full chip.
Run `python3 tests/test_conn_arrays.py build-release/svlens` from the project
root to check exact ranges, negative pairs, both trace directions and partial
input severity in standalone and combined analysis.

The four-state oracle checks all 512 binary combinations of `sel`, `a` and `b`. The clock is unused. Nine contested bits resolve to X whenever their independent drivers disagree, 256 times each. Ten undriven receiver bits stay Z. Every other observed bit takes both 0 and 1 without X or Z. The oracle compares each receiver word with every producer's distinct waveform and checks the receiver's flattened output. The waveforms establish these fixed direct copies, with no claim about arbitrary logic.

In `switched` two complementary enables share one word without contention. Counting drivers alone can overreport this control. Both ascending and descending unpacked declarations are exercised, including nonzero bounds and a different packed bit direction across a port. Actual and formal unpacked dimensions use the same direction because Icarus 12 and Yosys with read_slang disagreed on opposite-direction binding in a separate probe.

[sweep.py](sweep.py) enumerates all 32 positions in each of 72 layouts
of a two-bank array. One whole-word assignment competes with one bit in
that word or a different word. The expected offsets follow the declaration
order from right to left, including negative bounds. These 2,304 collisions
and 2,304 controls use a coordinate calculation, separate from the 512-input
simulation above. Run `python3 tests/test_conn_drivers.py build-release/svlens`
from the repository root.

## Optional OpenTitan receiver

[timer_probe.sv](timer_probe.sv) instantiates the original [timer_core.sv](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/rv_timer/rtl/timer_core.sv#L20-L46) with two comparators. The wrapper injects a two-bit gap at `limits[1][1:0]` and restores it when `Repair=1`. The gap belongs to this fixture. Supply a local copy of the original file from OpenTitan revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`.

```sh
rtl=/path/to/opentitan/hw/ip/rv_timer/rtl/timer_core.sv
python3 check_oracle.py "$rtl"
svlens conn timer_probe.sv "$rtl" --top timer_probe --format json -o broken
svlens conn timer_probe.sv "$rtl" --top timer_probe -GRepair=1 --format json -o repaired
```

The oracle compares both versions for all 4,096 combinations with the two limits and current time in 0 through 15. Another 128 one-hot inputs cover every limit bit. With the gap, interrupt 1 is X. After repair both interrupts equal the expected unsigned comparisons. Comparator 0 and its independent source path are intact in both versions. This is a combinational input check with the timer active. It does not exercise its counter or reset sequence.

## Word copies in combinational loops

[loops/labels.csv](loops/labels.csv) gives the two destination nibbles of
each [loop](loops/loops.sv). For example, `a0|b1` means the high selector
case reads bits 0 through 3 of input a and the low case reads bits 4 through
7 of b. A single source needs no selector. `x` marks a word with no write.

Run `python3 loops/check_loops.py` from this directory with Yosys and the
Slang plugin. It checks 72 output bits across nine designs after loop
unrolling. Cases include descending indices, a tied selector, partially
equal arms, skipped words, zero iterations and repeated writes. This checks
the resulting circuit wiring, including mux polarity. The svlens regression
requires possible bit sources, direct versus conditional flow, missing
drivers and fan-in at the affected word.

[selectors.sv](loops/selectors.sv) checks two distinct bits of one
selector. Bit 0 controls the two outer pairs of destination bits, bit 1
the middle four. The same oracle checks all eight select pins. JSON with
or without `--trace` must preserve the three intervals separately.

[Signed port cases](signed_ports/README.md) distinguish numeric changes
from field packing at 21 receivers, with an exhaustive Icarus check.

[Packed field selection](check_bits/README.md) pairs a SystemVerilog
function with its direct concatenation equivalent. Yosys checks both
the reduced receiver and the original command checker.

[Constrained column reads](columns/check_columns.py) use the same
[eight address patterns](../cdc_structural/routes/storage/orientation/labels.csv)
as the packed storage reset tests. Each runs with two wire orientations.
Run `python3 -B bench/conn_arrays/columns/check_columns.py` from the
repository root with Icarus Verilog on PATH. The 1,024 captures cover
all data and address values. The 64 source bit candidates include 32
reachable bits and 32 absent bits. The default report, fan-in trace
and fan-out trace must all agree with those independent offsets.
