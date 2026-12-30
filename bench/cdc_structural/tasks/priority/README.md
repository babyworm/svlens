# Priority of conditional task writes

These original SystemVerilog examples ask which launch FFs affect the
value sampled by a receiver after one destination edge. The source FFs
`p` and `t` use `src_clk`. The automatic task runs on an unrelated
`dst_clk`. It receives `p` as `r` and `t` as `l`. All receiver writes
are nonblocking.

Consider the first two rows in [labels.csv](labels.csv).

```systemverilog
// overwritten_data
q <= r;
if (r) q <= l;
if (r) q <= r;

// same_guard
q <= r;
if (r) q <= r;
if (r) q <= l;
```

In the first task, the final write replaces every scheduled write of
`l`. The receiver always samples `r`. Reversing the conditional writes
allows `l` to reach `q` when `r` is 1. An X or Z condition takes
neither write, so the default remains visible.

## Reproduce

Use Python 3.10+, Icarus Verilog and Yosys from the repository root.
Omit `--sat` to run only the four-state and role simulations.

```sh
python3 -B bench/cdc_structural/tasks/priority/check_labels.py --sat
```

[check_labels.py](check_labels.py) generates the RTL and uses the
[bounded task replay](../bounded/check_labels.py) for the original
circuit. Importing `cases()` requires only Python.

```python
from bench.cdc_structural.tasks.priority.check_labels import cases

for case in cases():
    print(case.name, case.roles, case.limit)
    rtl = case.rtl
```

Save `case.rtl` as `top.sv` to run
`svlens cdc --top top --strict --format all top.sv`. Every active pair
has one receiving stage and expects `Ac_cdc01 VIOLATION`. Check both
possible sources for every receiver, including `snapshot` when present.
`case.sources[dest]` lists the active sources.
`case.roles[dest][source]` covers all pairs.

## Ground truth

1. For the original task, Icarus checks all 16 combinations of 0, 1, X
   and Z against the independent receiver expressions in the CSV. A
   launch is active if changing that bit can change the receiver while
   the other launch stays fixed in a binary state.
2. A second elaboration separates reads on the data side from reads in
   conditions. The variables `gr` and `gl` drive the latter, including
   assignments to the local used only as a guard in `rebound_guard`.
   Icarus checks all 16 binary settings of `p`, `t`, `gr` and `gl`.
   Tying the guard inputs back to their data values must reproduce the
   four original binary results.
3. Holding the other three bits fixed, a change caused by just a data
   input earns `data`, just a guard earns `control`, and both kinds of
   witness earn `both`. A pair with neither is `absent`. Independent
   guard inputs are a labeling experiment. The original circuit decides
   whether a crossing is active.
4. Yosys SAT starts at each binary source state with arbitrary initial
   receiver contents. It verifies the next sampled values for all four
   original states and all 16 split states. The 24 designs give 384
   four-state simulations, 384 binary role probes and 480 SAT checks.
   These checks describe the sampled RTL value. They do not establish
   metastability behavior, clock timing or protocol safety.

## Ordinary cases

The 20 circuits cover 44 candidate FF pairs. The labels include 11 data
paths, 3 control paths, 21 with both roles and 9 exclusions.

| Cases | Property under test |
| --- | --- |
| overwritten_data, same_guard, intervening | The last eligible write wins, including across a different guard. |
| guard_only, module_value | A read of a task input or module FF disappears with its overwritten write. A selector between identical values has no influence. |
| live_guard, default_preserved | The selector still matters with a different default. The default can retain the otherwise overwritten source. |
| distinct_guards, opposite_guard, rebound_guard | Different conditions, inverse conditions and a reassigned local can select different values. |
| order, late_l, late_r | Source order matters when both conditions are true. X and Z also distinguish the default from a two-state reduction. |
| two_targets, target_interleave | A write to another destination cannot replace a scheduled update to this receiver. |
| xor_shadow, not_shadow | A repeated XOR or inverse guard leaves only the default source. |
| changed_op, changed_input | The same inputs with a different operator, or a different operand with the same operator, keep the earlier write live. |
| statements | Two conditional writes repeat 32 times. Only the last pair and default affect the receiver. |

## Coverage controls

The four larger tasks each have two active source pairs. The
`case.limit` tuple gives the expected reason and bound for one
`Setup_task` notice under the bounded policy. A notice explains an
analysis gap. All eight missed crossings still count as false negatives
when the call cannot be expanded.

| Case | Bound | Construction |
| --- | ---: | --- |
| call_depth | 8 nested calls | Ten calls pass `(a ^ b, a)`. |
| write_barrier | 128 statements | Each of 64 writes samples a newly assigned task local. |
| expression_depth | 8 levels | Invert an XOR five times inside a single expression. |
| expressions | 16,384 visits | Eleven updates of `v = (v ^ l) & (v | l)` duplicate the prior expression. |

## Before the fix

svlens 0.5.4 at `1ef3d15`
produced the same results with and without `--extended-checks`.
On the original 15 small tasks the report and graph contained 27 true positives,
6 false positives, 1 true negative and no missing ordinary pairs.

The extra pairs were all `t -> q` in `overwritten_data`, `intervening`,
`guard_only`, `module_value`, `live_guard` and `target_interleave`.
The graph also gave `p -> q` both roles in `overwritten_data` and
`intervening`. Their independent guard probes showed data alone.
The four coverage controls reported the expected limits and omitted
all eight active pairs.

After eliminating superseded writes, both modes report all 27 active
pairs and exclude all seven inactive pairs with the expected roles.
At `97966b2`, the larger `statements` case still missed both active
pairs. Each new shadow case added one false positive. Comparing
unchanged operands and operators recovers the two missed pairs and
excludes both false positives. The expanded set has a new statement
limit control, `write_barrier`, to keep coverage failures visible.

## Before optimization

The [arrival experiment](arrivals/README.md) checks the intermediate
muxes separately. All eight discarded sources disappear during synthesis.
Three can cause pulses in the unoptimized cone when select pins arrive
at different times. Keep that evidence separate from the settled labels.

Use `--deep-tasks` to recover all eight active pairs in the four
default pressure cases. [The boundary controls](../bounded/README.md#higher-limits)
check each larger limit separately.
