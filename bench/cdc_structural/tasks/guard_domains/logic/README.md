# Selector logic at the first receiving stage

The [generator](designs.py) reuses all seven [guarded receivers](../README.md).
Each of 14 controls appears directly in the receiver and through one
width-preserving wire named `tap`. The 196 circuits isolate how moving a
control expression onto a wire affects a tool's interpretation.

The [labels](labels.csv) describe FF pins and binary behavior. They apply
to every receiver form and both placements. The source FF `src` samples
`src_i` on rising `src_clk`. The two receiving registers use rising
`dst_clk`. `stages` counts serial registers from src to q after constant
propagation. The `off` rows collapse to zero.

## Reading a label

`sel_clock` and `sel_edge` identify the FF that samples `sel_i`, if present.
`extra` names another input to the control expression. `other` samples
`other_i` on rising `ctrl_clk`. A direct `sel_i` is a primary input with
no specified clock. In `mixed_input`, it can differ from the stored `sel`.

`pass1` and `pass2` are bit strings. Read them left to right in ascending
unsigned order of the available inputs, `sel` first and `extra` second.
A 1 copies `src` into stage1, a 0 writes zero. The reset must be inactive.

* The one-bit receivers pass a high selector. The three case forms use a
  two-bit selector and pass `00`. The inverter is bitwise, so `pass2=0001`
  means that only `sel=11` passes.
* The mixed controls use bitwise AND. With two-bit inputs, position
  `4 * sel + extra` of `pass2` is 1 when their set bits do not overlap.
* In `masked_and` and `masked_or`, an AND with zero or an OR with all
  ones removes the effect of `other`. The result equals `sel`. In
  `low_bit`, the low bit of `other` is ORed with `sel` and can change
  the capture even when its high bit is blocked.
* In `absorbed`, `sel | (sel & other)` equals `sel`. No constant marks
  the dead leg, and `other` cannot glitch the result even when it changes
  at another time than `sel`.
* The reset controls clear both receiving registers to zero with active-low
  `mode_i`, asynchronously or synchronously. Otherwise stage2 copies the
  previous stage1. The selector FF has no reset.

## Reproduce

From the repository root, use Python 3.10+ and Yosys with the Slang plugin.

```sh
b=bench/cdc_structural/tasks/guard_domains/logic
python3 -B "$b/test_logic.py"
python3 -B "$b/check_labels.py" --save build/guard-logic
```

Omit `--save` for temporary files. Each saved directory contains the
standalone RTL and scripts, pin graphs and logs from both readers.
The checker inspects 392 netlists. It runs `opt` for tied controls and
checks the resulting direct chain or constant output. For dynamic controls,
4,088 SAT queries cover the binary first-stage truth tables and asserted
resets. Clock pins, polarities and the second-stage D input are checked
separately. The checker inspects asynchronous clear pins before `async2sync`
and holds the reset level fixed during each transition.

These labels do not predict CDC rule severity or physical safety. They
leave X/Z semantics, analog settling, glitch timing, reset release and
data-hold outside the experiment.
