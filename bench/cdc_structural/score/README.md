# Structural CDC regression scores

Score one `svlens` binary against fixed FF-pair labels for CDC alerts
and the debug graph. Python 3.10 or newer and a local binary are enough. From the
repository root, run the same command with each build.

```sh
python3 -B bench/cdc_structural/score/score.py build-release/svlens --json scores.json
python3 -B bench/cdc_structural/score/score.py build-release/svlens --extended-checks > extended.json
python3 -B bench/cdc_structural/score/score.py build-release/svlens --network-json --deep-tasks --json deep.json
python3 -B -m unittest discover -s bench/cdc_structural/score -v
```

Without `--json FILE` the JSON goes to stdout and the summary to stderr.
Each report identifies the binary by filename and SHA256. All runs use
`--strict`. A tool failure, timeout, malformed report or inconsistent
exit count stops the run. Only completed analyses are suitable for comparison.
The original 424 alert labels stay in `datasets`. The additional cases
use `--format all` and appear under `routes`, with separate counts for
the JSON alerts and the directed graph embedded in the HTML report.
For builds with a standalone graph, add `--network-json` to either command.
This runs the route cases with `--format json --network-json` and reads
`cdc_network.json` alongside `cdc_report.json`. Both inputs are required.
The score schema and reference population are the same for both exports.

## Reference

The labels come from the fixture CSVs. The linked instructions reproduce
the underlying simulation or synthesis checks independently of svlens.

* [Counts](../counts/README.md) and [reductions](../reductions/README.md)
  each check 16 pairs using the asynchronous [clock file](../clocks.sdc).
  A live lane is raw. A masked lane permits silence or an INFO exclusion.
* [Tasks](../tasks/README.md) uses the same clocks. The variants cover
  packed inputs, nested and named arguments, outputs, local copies and
  masks. A remote driver of a one-stage reader is raw. Its two-stage
  counterpart expects INFO. A local driver makes the remote pair absent.
  The mask cases score the four first writes. Their two local followers
  are outside this population. A generated writer can add one
  `genblkN` to `top.first` or `top.raw`. Only that scope is normalized.
* [Routes](../routes/README.md) uses the RTL clocks and the original
  generators for wide buses, packed readers and third stages, plus the
  eight fixed bypass pairs. The third-stage suite sets `--sync-stages 3`.
  Both depths flag bus coherency under `Ac_cdc04`. A full third copy
  expects CAUTION and `three_ff`. A partial copy expects VIOLATION and
  `two_ff`. There are no negative examples in this suite.

Raw, mixed and control readers expect `Ac_cdc01` VIOLATION. Clean copies
expect `Ac_cdc01` INFO. A logic input before two stages expects `Ac_cdc02`
CAUTION. An exposed first stage expects `Ac_cdc05` VIOLATION.

## Reading a dataset

Each `datasets` entry counts a pair once per variant. Any `Ac_cdc*`
CAUTION or VIOLATION for that exact pair is an alert. Other rule families
are outside this score. A positive pair missing from a valid report is
an FN. A negative pair with no alert is a TN, even when the expected
INFO evidence is missing.

* `tp`, `fn`, `fp` and `tn` sum to `labels`. Recall is TP/(TP+FN) and
  `fpr` is FP/(FP+TN). An empty denominator gives JSON null.
* `missing` lists FN keys and `extra` lists FP keys. `omitted` lists live
  paths with no row, including clean copies. `alert_as_info` identifies
  missed alerts that received INFO. `missing_info` and `unexpected_info`
  distinguish an unreported copy from an INFO row on an absent path.
* `wrong_rule`, `wrong_category` and `wrong_sync` track exact policy errors
  independently. `wrong_depth` checks the count in the third-stage suite.
  A warning under the wrong rule still counts as an alert.
  `duplicates` identifies repeated pairs and `unexpected` lists pairs
  outside the reference. These lists can overlap. `evidence` maps their
  keys to expected roles and observed category, rule, synchronizer and
  stage count in that order.

Keep the sets separate. The 240 packed reader examples are correlated
variants of one template. These scores measure regression coverage under
the stated policies and provide no estimate of chip-level error rates.

## What changes with the reference stage

`stage_comparison` reuses the same svlens evidence on 113 automatic-task
designs (384 candidate pairs). It includes the boundary, branch, actual,
effect, predecessor, reference and reference-update sets. These pairs
already occur in `routes`. Never add the four views to the primary score.

| View | Reference | Active pairs |
| --- | --- | ---: |
| `settled` | Change one binary launch input and compare sampled values | 233 |
| `noopt` | Yosys pins after `proc -noopt` | 242 |
| `proc` | Yosys pins after `proc`, also the primary reference | 239 |
| `opt` | Yosys pins after `proc; opt` | 233 |

Each entry in `views` has `alerts` and `graph` scores. A missing pair in
one reference invalidates the comparison. The 13 entries in `differences`
give each pair's expected roles at all stages, reported categories and
graph roles. A repeated selector can reach a mux pin yet have no effect
on settled data. An INFO exclusion still counts as a missed alert under
a positive structural label. A warning on a binary-independent selector
still counts as a false alert under `settled`.

These are alternative definitions of the target. A logical dependency
does not establish a timing hazard, and binary sensitivity cannot test
glitches or X/Z propagation. Where a frontend cannot lower the original
task, the pin checks use an [inline receiver](../tasks/bindings/references/README.md).
The original RTL is replayed separately. See the generator in each
family for the exact reference and scope.

## Additional route and alert checks

Each family in `routes` has two views. Their populations overlap. Do
not add their totals. The nine original in-budget families have 266 alert labels
and 388 graph labels. Long calls in the original task suite add eight
labels to each. Bounded tasks add 66 alert and 73 graph labels. Ordered
task writes add 52 labels to each view. Function branches add 16 pairs
and complementary guards add 10 to each view. Control flow adds 192
pairs to each view. [Conditional function writes](../tasks/bindings/branch_effects/README.md)
add 120 scalar pairs, 288 packed-bit pairs, 168 pairs for disjoint writes
plus 54 pairs for unchanged middle bits, 342 pairs for overlapping
ranges, 358 pairs for indexed local writes, 142 pairs for signed
addresses and declared bounds, and 204 pairs for indexed updates to
shared state to each view. The [word reassembly controls](../tasks/bindings/branch_effects/overlay.md)
add 576 pairs using only blocking writes and a subsequent read.
[Combining fixed and addressed writes](../tasks/bindings/branch_effects/address_overlay.md)
adds 384 pairs with known bounds and different statement orders.
[Local address copies](../tasks/bindings/branch_effects/local_index.md)
add 336 pairs before and after a selector changes.
[Fixed selector bits](../tasks/bindings/branch_effects/constant_index.md)
add 240 pairs where the reachable lanes depend on the last write. A caller
may sample the previous or updated value depending on the index and
statement order. [Shared selector writes](../tasks/bindings/branch_effects/shared_updates/README.md)
add 360 pairs, including a return to the same selector. [Opposite
branches](../tasks/bindings/branch_effects/correlated/README.md) add
228 pairs judged against the sampled RTL value. A warning caused by
unequal arrivals counts as an extra alert against that reference.
The [split arrival experiment](../tasks/bindings/branch_effects/correlated/arrivals/README.md)
scores pulse evidence separately. [Branches writing two words](../tasks/bindings/branch_effects/words/README.md)
add 96 pairs. Compare each destination independently, including the 29
absent pairs that detect spurious cross-word dependencies. [Copying back
task results](../tasks/bindings/branch_effects/words/copyout/README.md)
adds 54 pairs for output and inout arguments. Four additional controls
cover initialization history and repeated arguments outside this count.
[Direct writes with output arguments](../tasks/bindings/branch_effects/words/mixed/README.md)
add 84 pairs, including 52 absent pairs. They separate an assignment
visible during the call from a formal that overwrites the actual at
return. Keep both duplicate-output controls outside the scores.
Count active pairs in pressure cases as misses when only a coverage
notice is available.

* `alerts` follows the same policy as `datasets`. `observed` is a row
  histogram by rule, category and severity. Duplicate rows still score
  only one pair. `wrong_severity` checks high for VIOLATION, medium for
  CAUTION and info for INFO. The evidence arrays append the observed
  severity to the four fields used in `datasets`.
* `graph` scores the presence of named FF pairs, including same-clock
  intermediate steps. An active edge with an incorrect role is a graph
  TP with a separate role error. `graph_only` lists graph FPs with no
  corresponding alert. `no_bit_info` is the subset whose INFO data-hold
  reason starts with `No bit of `. These counts never turn INFO into an
  alert. An unlabelled graph edge is outside the score.
* `verified` requires both FFs to be present. An absent pair must have
  no edge. An active pair needs exactly one edge, a path, and matching
  graph flags and bit maps for its role and labelled lanes. `both`
  requires a control example and a data example in either order.
  `verified_roles` breaks the count down by expected role.
* `missing`, `extra`, `duplicates`, `unbound`, `wrong_role` and
  `wrong_bits` identify failures. `unverified` identifies a live edge
  without path or bit evidence. A missing FF can give a silent negative
  in the presence score, but never a verified negative. `partial` marks
  incomplete traces independently. A partial trace can still show the
  exact requested bit and role.

### Labels and replay

[route_pairs.py](route_pairs.py) expands fixed inputs before reading any
report. To reproduce the labels, run the following from the repository
root with Yosys, its Slang plugin, Icarus Verilog and Verilator on PATH.

```sh
d=bench/cdc_structural
python3 -B "$d/routes/enable/check_labels.py"
python3 -B "$d/routes/mux/check_mux.py"
python3 -B "$d/routes/pages/check_pages.py"
python3 -B "$d/routes/cone/check_cone.py"
(cd "$d/routes" && python3 -B -c 'from check_project import verify_roles; verify_roles()')
python3 -B "$d/tasks/rewrite/check_labels.py"
python3 -B "$d/tasks/rewrite/limits.py"
python3 -B "$d/tasks/bounded/check_labels.py" --sat
python3 -B "$d/tasks/bounded/check_labels.py" --sat --boundaries
python3 -B "$d/tasks/priority/check_labels.py" --sat
python3 -B "$d/tasks/bindings/check_labels.py" --sat
python3 -B "$d/tasks/bindings/boundaries/check_labels.py" --sat
python3 -B "$d/tasks/bindings/branches/check_labels.py" --sat
python3 -B "$d/tasks/bindings/flow/check_flow.py" --native
python3 -B "$d/tasks/bindings/flow/counter_index/check_labels.py" --native
python3 -B "$d/tasks/bindings/branch_effects/check_labels.py"
python3 -B "$d/tasks/bindings/branch_effects/split.py"
python3 -B "$d/tasks/bindings/branch_effects/overlap.py"
python3 -B "$d/tasks/bindings/actuals/check_labels.py" --sat
python3 -B "$d/tasks/bindings/effects/check_labels.py" --sat
python3 -B "$d/tasks/bindings/predecessors/check_labels.py" --sat
python3 -B "$d/tasks/bindings/references/check_labels.py" --sat
```

* [Enable](../routes/enable/README.md) checks the crossing from `src`
  to `first` and the local `first`, `en` and `side` inputs of `q`.
  In `competing`, `first` supplies data and a second source competes
  for the same input. In `self_gate`, `first` supplies both data and
  control. Only a clean enabled copy expects INFO.
* [Mux](../routes/mux/README.md), [page selection and indexed writes](../routes/pages/README.md)
  and [endpoint loops](../routes/cone/README.md) expect a violation for
  each active asynchronous data or control input. [Wide role cases](../routes/README.md#active-roles-at-the-route-limit)
  check the tag at offsets W+1 and W+2. All other checked pairs are scalar.
* [Task rewrites](../tasks/rewrite/README.md) score the last scheduled
  value. Raw mode checks both launch inputs to `q`. Synchronized mode
  checks both two-stage chains and their final inputs to `q`. A shared
  XOR expects `Ac_cdc03` CAUTION for both crossings. A surviving copy
  expects `Ac_cdc01` INFO for both.
* `tasks/rewrite/in_budget` and `tasks/rewrite/over_budget` describe
  paired calls with the same RTL transfer. Both should complete. The
  family names retain the original budgets for comparison with old builds.
* [Bounded tasks](../tasks/bounded/README.md) include launch candidates
  for every receiver, including snapshots, and the local edge of each
  two-stage circuit. `coverage` is keyed by case. A folded case should
  complete without a stop. Each pressure case expects one `Setup_task`
  notice with the correct task name, category and limit. Identical
  limits in different cases count separately. A correct notice still
  leaves any missing active pair as an FN. With `--deep-tasks`, all nine
  default pressure designs (bounded and priority) should complete without
  a notice. The alert labels and graph labels are identical in both runs.
  The JSON records `deep_tasks` separately from `extended_checks`. Larger
  [boundary controls](../tasks/bounded/deep.csv) run separately so the
  comparison uses the same population for each build.
* [Task input and local bindings](../tasks/bindings/README.md) use
  structural pin roles, including the three repeated guard circuits.
  The same set carries separate labels for the sampled value after all
  inputs settle. [Boundary cases](../tasks/bindings/boundaries/README.md)
  add 102 candidate pairs. Only Yosys `proc` pin labels feed these
  structural scores. A path visible only before or after that stage can
  disagree with this reference. The undriven control is excluded.
* [Function results in task calls](../tasks/bindings/actuals/README.md)
  add 82 pairs across 21 circuits. All three synthesis stages agree on
  the 47 active and 35 absent pairs. Five additional controls with side
  effects have their own comparison to keep evaluation order explicit.
* [Branch cases](../tasks/bindings/branches/README.md) include complete
  conditional functions, call arguments and two complementary writes to a
  local. All three netlist stages agree on the 25 active pairs and one
  absent pair. Four incomplete writes stay outside this score.
* [Automatic control flow](../tasks/bindings/flow/README.md) checks
  64 calls in asynchronous and local-clock configurations. The 64
  alert positives and 128 negatives include a permanently unused
  argument. The graph has 128 active and 64 absent pairs. The two
  original loop variants add six labels to each view. The ten counted
  loop designs add 30 labels, including 10 positive alerts, 20 negative
  alerts and an equal split of data, control and absent graph pairs. A missing
  positive pair still counts as a miss when `Setup_task` identifies
  the unresolved write. The two-state selector and result contrasts
  add 12 alert positives, 24 negatives and 36 graph labels.
* [Counter indices](../tasks/bindings/flow/counter_index/README.md)
  add four positive and eight absent pairs. The final loop iteration
  selects a constant bit of the counter. The declaration direction
  determines which launch FF is captured. Native Yosys observations
  stay separate from the expected source.
* [Ordered function effects](../tasks/bindings/effects/README.md) add
  34 active and 30 absent pairs across 16 circuits. Score only the two
  launch FFs against the two receivers. Seven contrasts and two calls
  with competing argument effects stay outside the population.
* [Earlier writes](../tasks/bindings/predecessors/README.md) add 38 pairs
  across eleven tasks. These include the caller assignment that a later
  task overwrites. Three independent controls check reversed statement
  order, a conditional overwrite and swapped launch signals.
* [Task references](../tasks/bindings/references/README.md) add 72 pairs
  across 18 circuits including six alias and input-copy controls. Original
  binary captures come from Verilator. Inline controls supply independent
  pin roles and SAT checks.
* [Ordered task writes](../tasks/priority/README.md) check the final
  value of each receiver and independently vary data and guards for
  role labels. An earlier nonblocking assignment can affect a snapshot
  even when a later assignment replaces it at the main receiver.
