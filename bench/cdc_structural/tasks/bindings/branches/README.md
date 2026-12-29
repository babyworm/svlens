# Function branches and consecutive task guards

These 12 small SystemVerilog designs test whether a tool follows both the
data and the selector across an automatic task call. The launch FFs
`p` and `t` use `src_clk`. The task writes `q` on `dst_clk`. In every
scored design, changing either launch FF can change the captured bit.

## Reproduce

Run from the repository root with Python 3.10+ and Icarus Verilog.
The second command adds Yosys. Both use temporary files. The reference
run used Icarus 12.0 and Yosys 0.72+34 (`f91aacab1`).

```sh
python3 -B bench/cdc_structural/tasks/bindings/branches/check_labels.py
python3 -B bench/cdc_structural/tasks/bindings/branches/check_labels.py --sat
```

The [generator](check_labels.py) produces standalone designs and needs
only Python when imported. Each [label](labels.csv) includes the original
four-state receiver expression and both launch roles.

```python
from bench.cdc_structural.tasks.bindings.branches.check_labels import cases, controls, references

for case in cases("function_branches"):
    print(case.name, case.rtl, case.values, case.pin_roles)
for gap in controls():
    print(gap.name, gap.signal, gap.receiver)
for ref in references():
    print(ref.name, ref.stage_roles)
```

## Scored pairs

The 13 receivers give 26 candidate FF pairs. Every `q` has a data path
from `p` and a control path from `t`. In `branch_sibling`, the second task
argument also sends `t` to `snapshot` as data. The `p` to `snapshot` path is
absent. These 25 active pairs are unsynchronized in the fixtures.
The same labels hold for settled binary sensitivity and for all three
Yosys stages. A synchronous reset on the receiver counts as control.

* `function_branches` uses a complete procedural `if/else`. The call
  moves inside the task, into an actual argument, through an outer
  function, or next to another argument. `branch_swap` swaps the two
  expressions. `branch_negated` reverses the condition. For binary inputs
  these last two designs agree. At `p=0, t=X` their outputs are 1 and 0.
* `complementary_branches` writes a local with successive `if (l)` and
  `if (!l)` statements. Reordering writes or explicitly initializing the
  local to X preserves all 16 outputs. When `l` is X or Z neither write
  executes. The automatic local reads X. The two `clear` designs replace
  one arm with zero. At `p=1, t=X`, `branch_clear` captures 0 and
  `pair_clear` captures X.

## Independent checks

Icarus replays all 16 combinations of 0, 1, X and Z per circuit. With
`--sat`, Yosys proves the four binary launch states and repeats them
with just the selector reads forced low and high. This gives 144 proofs
for the scored designs. The [pin checker](../boundaries/check_stages.py)
traces each receiver to the launch FFs after `proc -noopt`, `proc` and
`proc; opt`. Icarus also replays all three emitted netlists.

All 144 binary netlist comparisons agree. On the 12 scored designs, the
respective stages differ from RTL on 40, 40 and 46 X/Z vectors.
`lowered_q()` checks the emitted values. Before optimization a mux can
merge two alternatives on an unknown selector. For both `clear` cases
the optimized Verilog uses a synchronous reset with `if (!t)`, so an
unknown selector takes the data arm. These differences describe the
specified netlist simulations. They do not establish physical glitches.

## Separate controls

`references()` replays the existing [equal-arm designs](../boundaries/README.md)
`repeated_not_inner`, `repeated_not_actual` and `complementary_if`.
All keep a `t` selector at `proc` and lose it after optimization.
They contribute no additional scored pairs.

`controls()` returns four incomplete writes. At binary `t=0`, both
values of `p` expose an unwritten local at the indicated receiver.
`gap_single` omits the second write. `gap_repeated` repeats the same
guard. `gap_changed` changes the guard variable between tests.
`gap_sample` reads the local into `snapshot` before the second write,
even though the final `q` is defined. For svlens each should retain
`Setup_task` with kind `local_value` at `top.receive.v`. These controls
check RTL and netlist behavior separately from the binary pair scores.
