# Which edge launches the selector?

The [21 circuits](designs.py) vary only the selector FF's clock and edge
within each [guarded receiver](../guarded_capture/designs.py) form.
The seven forms use inline `if` and `case`, a ternary with each condition,
and three tasks. The [labels](labels.csv) record the clock, edge, selector
width, value that passes the source, fallback and destination stage count.

| Domain | Selector event | Value sampled from sel_i in the test |
| --- | --- | --- |
| dst_pos | Rising dst_clk | rise |
| dst_neg | Falling dst_clk | fall |
| ctrl_pos | Rising ctrl_clk | ctrl |

The source FF samples `src_i` on rising `src_clk`. On a rising `dst_clk`,
stage1 samples the source when the pre-edge selector matches `pass_if`,
otherwise zero. The enable is one bit. The case match uses two bits equal
to `00`. Stage2 samples the previous stage1 and drives `q`.

## Reproduce

From the repository root, use Python 3.10+, Icarus Verilog and Yosys with Slang.

```sh
b=bench/cdc_structural/tasks/guard_domains
python3 -B "$b/test_guard_domains.py"
python3 -B "$b/check_labels.py" --save build/guard-domains
```

Omit `--save` to discard generated files. Each row also runs with two intervening
wires. The simulator checks 2,688 binary vectors across 42 designs.
It varies the source bit and the three selector values
independently. Each trace records the selector after those three edges,
stage1 after the next destination rise and q one rise later.

Yosys native and Slang check 84 lowered netlists for FF clock pins and
polarities, mux arms and control, the stage1 to stage2 connection and the
output. The two wire names must refer to the original signal or a
chain of width-preserving buffers. Both simulation and native pin checks
must reject a reversed selector edge, a changed clock, a nonzero fallback
and an inverted wire.

These facts describe ideal binary behavior under the stated stimuli and
the synthesized topology. No clock relationship, physical CDC safety,
data-hold, or rule severity is inferred. The opposite edge on `dst_clk`
shares its clock net with the receiver.
