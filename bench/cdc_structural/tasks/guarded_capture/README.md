# Guarded first-stage captures

The [ten reductions](designs.py) isolate a selector in front of a first
receiving FF. The [labels](labels.csv) describe the pins after Yosys
process lowering and the first-stage D value for binary inputs. The
checker never calls svlens or assigns a rule, severity or safety verdict.

Three reductions come from [task_branch_outputs.sv](../../../../tests/cdc/basic/task_branch_outputs.sv).
The checker also reads that file unchanged and verifies the original pins.

| Case | Source | Receiver | Condition for copying the source |
| --- | --- | --- | --- |
| `task_if` | a3 | s1_en to s2_en | en_b is 1 |
| `task_case` | a4 | s1_case to s2_case | k_b is 00 |
| `task_local` | a6 | s1_local to s2_local | en_b is 1 |

The source runs on src_clk in each reduction. Seven cases use a selector
registered on dst_clk, pass zero on the opposite arm and have a second
FF on dst_clk. Only that FF's D pin uses stage1. In the reduced RTL its
nonblocking sample precedes task copy-out in the same block to remove
simulation scheduling races. The case comparisons use the two-bit zero
test. The other comparisons use a one-bit enable.

`Sample.candidate` identifies these seven topologies. It does not establish
metastability containment, glitch freedom or data-hold. The controls
change one property each. In `remote`, ctrl_clk launches the selector.
In `two_data`, another FF on ctrl_clk drives the opposite mux arm.
In `single`, stage1 drives the output directly.

## Reproduce

Use Python 3.10 or newer, Icarus and Yosys with Slang. Run from the repo root.

```sh
b=bench/cdc_structural/tasks/guarded_capture
python3 -B "$b/test_guarded_capture.py"
python3 -B "$b/check_labels.py" --save build/guarded
```

The two readers check three original paths each and ten reductions each.
Yosys SAT proves stage1 after one abstract transition for all 56 binary
vectors and q one step later for the 52 vectors with two stages, for
216 proofs across both readers. Clock pins and stage1 fanout are checked
in JSON because SAT advances all FFs together.

Icarus replays 352 vectors on RTL and on each lowered netlist. In each
trace the columns hold src, sel, other (zero if unused), the observed
stage1 and q pair, and the reference pair. For RTL, the reference is the
four-state expression. For each netlist, it is the measured RTL. Binary
mismatches fail. Unknown-state mismatches are counted separately since a
procedural if or case can take its false arm where a ternary merges bits.
With both data arms Z and the selector X or Z, Icarus 12 returned Z and
14 returned X. Those two RTL rows record the observed pair and accept
either xx or zz.
