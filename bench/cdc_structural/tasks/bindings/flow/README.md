# Automatic task and function control flow

Each DUT sends a captured value `p`, a one-bit control `t` and an unused
argument `u` through a call to `receive`. The receiver samples `p` when
`t` is 1 and its complement when `t` is 0. The output `u` keeps the unused
launch register visible. A case can call `choose` inside the task, pass its
result to the task, or compute the value in a task local.

From the repository root run

```sh
python3 -B bench/cdc_structural/tasks/bindings/flow/check_flow.py --native --save /tmp/task_flow
python3 -B bench/cdc_structural/score/score.py build-release/svlens --network-json
```

The first command uses Icarus Verilog and Yosys with Slang independently
of svlens. The optional native Verilog pass omits the 12 circuits with
return statements. The second command reports `tasks/bindings/control_flow`
in the route scores. To read the RTL and labels in Python import `cases`
from `bench.cdc_structural.tasks.bindings.flow.check_flow`.

* The 32 `_src` circuits have two direct asynchronous crossings into `q`.
  The 32 `_dst` controls clock `p` and `t` with `q`. In both sets `u`
  is asynchronous and should have no path to `q`. There are 64 positive
  and 128 negative alert labels.
* All 64 designs have the same pin roles. The D cone of `q` includes
  `p` as data and `t` as control. The 192 graph labels cover data, control
  and absence equally, including local paths.
* Replay every 0, 1, X and Z combination at RTL and all eight binary
  combinations on the synthesized netlists. Check the mapped launch
  D and clock pins and walk the receiver D cone. The procedural false
  arm is taken on X/Z. A binary case without a default leaves the
  automatic four-state value uninitialized on X/Z. The ternary merges
  opposite arms on an unknown selector. Report X/Z differences in
  synthesized netlists separately from binary influence.

The additional `loop_cases()` pair replaces the ternary function body
with a two-iteration loop. The first iteration writes `u` to the result
and the second overwrites it with the selected data. Both netlist checks
and the RTL replay cover these designs too. The separate
`tasks/bindings/loop` score keeps two expected asynchronous alerts, four
negative controls and six graph labels, even when the tool reports an
unresolved write.

## Two-state selectors and results

The 12 `two_state_cases()` score 12 asynchronous transfers, 24 alert
negatives and 36 graph pairs. A one-bit `bit` selector always takes one
of the two binary case labels, so a previous result containing `u`
cannot reach the output. With a four-state selector and a fresh `bit`
result, X or Z skips both writes and the result is initially zero.

For these last cases the script checks the default during elaboration
in both Slang and Icarus, then reports any runtime X on an unmatched
selector as `runtime_default_differences`. We observed this difference
in Icarus 12. The binary captures and D-pin checks remain mandatory.
Run with the `slang` command on PATH in addition to the Yosys plugin.
