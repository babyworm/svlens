# Short automatic task bindings

These 56 original designs use two launch FFs, `p` and `t`, on
`src_clk`. The task runs on `dst_clk` and writes one or two scalar
receivers, `q` and sometimes `snapshot`. Each call fits the task
expansion budgets. The 166 candidate pairs include both launches for
each of the 83 capture FFs.

## Replay

Use Python 3.10+, Icarus Verilog and Yosys from the repository root.
There is no dependency on svlens for label verification.

```sh
python3 -B bench/cdc_structural/tasks/bindings/check_labels.py --sat
```

[check_labels.py](check_labels.py) generates self-contained RTL. For
example, this writes the case that updates a by-value input after an
earlier assignment has sampled it.

```python
from pathlib import Path
from bench.cdc_structural.tasks.bindings.check_labels import cases

case = next(c for c in cases("formals") if c.name == "replace_input")
Path("top.sv").write_text(case.rtl)
print(case.sources, case.roles, case.pin_roles)
```

Run `svlens cdc --top top --strict --format all top.sv` to inspect that
design. Import `cases()` for all designs or `cases(family)` for one set.
All crossing candidates have a single receiving stage.

## What each family isolates

| Family | Cases | Comparisons |
| --- | ---: | --- |
| formals | 9 | Input assignment, compound update, aliased actuals, a nested call and an unchanged caller. An earlier scheduled write retains the pre-update value. |
| packing | 8 | A packed actual versus local concatenation, opposite declarations, replication, truncation, separate lane writes and one overwritten lane. |
| casts | 8 | Sign and zero extension from the formal versus explicit signed, unsigned and width casts. The low lane stays observable in `snapshot`. |
| locals | 9 | Procedural and ternary selection, blocking assignments in branches, defaults, case and casez, and local reads around a conditional update. |
| guards | 8 | Equal arms, aliased arguments, fixed selects and repeated tests. The same selector can reach different mux pins. |
| functions | 14 | Seven functions called inside the task or passed as actuals. They select one, both or neither argument and can read a module FF directly. |

## Three independent checks

* [labels.csv](labels.csv) gives the expected expressions and roles for
  the settled receiver. The [Icarus replay](../bounded/check_labels.py)
  checks all 16 combinations of 0, 1, X and Z for each design. It also
  toggles one source at a time in the four binary snapshots to establish
  `case.sources[dest]`. For X or Z in a condition, an `if` takes the
  false arm, a ternary can merge values and `casez` can match a Z.
* With `--sat`, Yosys proves the sampled value from each binary launch
  state with arbitrary initial receivers. In 17 designs it also forces
  the selector to each binary value while leaving any data use of that
  launch unchanged. The expected `case.roles[dest][src]` are `data`,
  `control` or `absent` after all occurrences settle.
* [check_pins.py](check_pins.py) follows the actual Yosys `proc`
  netlist upstream from each D pin. It checks both clocks, the launch
  FF inputs, and whether the source reaches the receiver through data,
  select or both kinds of pin. Use `case.pin_roles[dest][src]` when
  scoring the structural FF graph or crossing rules. These labels
  include 83 data, 11 control, 3 both and 69 absent pairs.

[guard_pins.csv](guard_pins.csv) records the three differences between
the two views. In `repeat_true` and `repeat_false`, the settled value is
always `p`. In `repeat_control`, `t` affects that value only as a
selector. In all three, `t` reaches two mux selects and a data pin
before optimization. Forcing the two selects to different values exposes
the otherwise unreachable arm. Yosys verifies that the receiver then
samples `t`. This models one possible arrival order. It establishes
neither a physical delay nor a CDC waiver.

The full replay covers 896 Icarus combinations, 56 netlists and 372
Yosys SAT checks. Of those SAT checks, 224 use the original RTL, 136
force the tied guards, and 12 separate the outer and inner guards.

## Regression baseline

For the original 55 cases at `71b1596` the normal and extended modes
gave the same counts. Against the pin
labels, the [pair scorer](../../score/README.md) found 33 of 95 active
crossings and no false violations among the 67 exclusions. No
`Setup_task` notice explained the missing pairs.

| Family | Active pin pairs | Missing pairs | Extra graph pairs |
| --- | ---: | ---: | ---: |
| formals | 16 | 14 | 0 |
| packing | 16 | 14 | 0 |
| casts | 14 | 7 | 0 |
| locals | 20 | 18 | 0 |
| guards | 11 | 0 | 3 |
| functions | 18 | 9 | 5 |

All eight extra graph pairs had INFO exclusions in the crossing report.
The graph also marked the selector `t` in `global_mux_actual` as data.
The two unsettled mux paths from `t` in `repeat_true` and
`repeat_false` received warnings with a settled-independence note.
They remain positive structural labels.


The added `read_updated_input` control checks `r = r; r = l; r = r;`.
The last assignment reads the new copy of `l`. Discarding the middle
assignment as overwritten would incorrectly select the original `r`.

[Boundary cases](boundaries/README.md) include a further 21 designs.
They label each pin across three synthesis stages and keep one undriven
example separate from the 58 scored pairs.

The [branch controls](branches/README.md) add 12 designs where a conditional
write can change the sampled result and four controls with a missing
automatic local value. The latter exercise coverage diagnostics separately.

The [ordered function cases](branch_effects/README.md) check a return
value and a separate shared variable in the same function call. Moving
a nonblocking sample before the call must change which FF supplies it.
The independent pin checks count both data and control edges.

## Which values require a register?

The [two-edge examples](temporaries/README.md) vary the starting state
and follow reads through functions and independent observer clocks.
They score retained state separately from the launch-to-receiver pairs.
