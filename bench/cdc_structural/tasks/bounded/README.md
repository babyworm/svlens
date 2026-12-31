# Automatic tasks under expansion limits

These original cases extend the [task rewrite controls](../rewrite/README.md#limits-and-coverage).
They separate a large source that can be reduced before expansion from a call
that still needs a coverage notice. The source FFs `p` and `t` use `src_clk`.
The receiving task runs on an unrelated `dst_clk`.

## Replay

From the repository root, run with Python 3.10 or newer and Icarus Verilog
on PATH. Add `--sat` to cross-check the binary states with Yosys.

```sh
python3 -B bench/cdc_structural/tasks/bounded/check_labels.py --sat
python3 -B bench/cdc_structural/tasks/bounded/check_labels.py --boundaries --sat
python3 -B tests/test_cdc_task_bounded.py build-release/svlens
```

[check_labels.py](check_labels.py) generates the RTL from [labels.csv](labels.csv).
Icarus checks all 16 combinations of 0, 1, X and Z at the two inputs.
It clocks the source, checks each receiver after one destination edge,
then checks an optional second stage one edge later. Output comparisons
use four-state case equality. The four binary combinations also identify
each source that can change a receiver while the other source stays fixed.
Yosys SAT starts with those source Q values and proves the captured
outputs match the checked simulation from arbitrary initial receiver states.

`cases()` yields `Case` objects without invoking either tool. Save `rtl` to
a file and run `svlens cdc --top top --strict --format all top.sv`.
Each `sources` entry maps a local receiver name to the remote launch FFs
that influence it. Both launch FFs are candidates for each receiver, so a
missing launch in the tuple is a negative label. With `second`, also check
the local edge from `q` to `qq` in the graph.

## Reducible cases

The 18 designs with an empty `limit` field have 23 active and 15 inactive
remote pairs. The expected rule depends on the wiring before the first FF.

| Wiring | Active pairs | Expected crossing |
| --- | ---: | --- |
| One receiving stage | 18 | Ac_cdc01 VIOLATION |
| Two stages with input logic | 3 | Ac_cdc02 CAUTION |
| Two stages with a direct copy | 2 | Ac_cdc01 INFO |

* Single-call wrappers can forward or swap the arguments. An odd number
  of swaps exchanges the sources. An even number restores the input order.
* Blocking writes change the task-local value immediately. In
  `local_snapshot`, the first nonblocking assignment samples `p` before
  the local changes. The final write to `q` samples `t`.
* In `scheduled_writes`, only the last of 48 repeated conditional pairs
  and the default value matter. Both launch FFs serve as data and
  control inputs. The [priority cases](../priority/README.md) vary the
  guards, data sources, assignment order and receiver independently.
* Repeated bitwise inversions have two outcomes depending on parity.
  With Z on the input, even a double inversion produces X. A repeated
  self-OR or self-AND also produces X for Z. The two-stage cases retain
  logic before the first FF. Treating these as wires can hide a caution.

## Pressure controls

The three designs with `limit` have six active remote pairs. Each asks
for a single `Setup_task` INFO notice identifying `task`, the limit kind
and its value under the current bounded policy. A partial expansion must
not present a prefix as a complete task. The notice records an analysis
gap. It gives no credit for detecting the six real dependencies.

| Control | Bound | Why the simple reduction does not apply |
| --- | ---: | --- |
| branched_calls | 8 calls | Every wrapper can take a separate write branch. |
| distinct_operands | 8 expression levels | The chain alternates real XOR inputs. |
| expanding_reads | 16,384 expression visits | The two reads feed different operations at each step. |

The labels describe the generated RTL and this diagnostic policy.
They establish neither metastability behavior nor protocol safety.

## Forwarding boundaries

[boundaries.csv](boundaries.csv) has 11 designs. The 9 recoverable
calls exercise direct or swapped forwarding, sequential blocks and
bitwise inversion. The final two-stage cases must retain the logic
even when an even number of inversions leaves binary values unchanged.

* `swap_before`, `swap_exact`, `swap_over` and `swap_exhaust` retain
  their original names at 123, 124, 125 and 128 calls. The old bound
  charged the receiver four statements in the same pool, missing the
  last two cases. `forward_block` repeats 128 calls with begin/end.
* `forward_limit` has 129 wrappers. The separate forwarding budget
  stops before the last call to `mix`. The stop must identify this
  call as well as the outer invocation.
* `computed_actual` has 11 consecutive input inversions.
  `invert_preserves_logic` has 128. `invert_swaps` passes `(~b, a)`
  through 13 calls. All three keep a logical operation at the receiver.
* `receiver_limit` forwards unchanged inputs and stops at the original
  bound on expression nesting inside the final receiver.

## Higher limits

Use `svlens cdc --deep-tasks` to retry the five calls that reached the
standard limits. Each should recover all active pairs without a notice.
The four pressure examples in [priority](../priority/README.md) use the
same option. A larger budget can increase time and memory at each call.

[deep.csv](deep.csv) adds nine independent controls. Run
`python3 -B bench/cdc_structural/tasks/bounded/check_labels.py --deep --sat`.
The fit cases exercise 15 nested wrappers plus the receiver, 512 pure
forwarders, 254 pairs of scheduled writes and 30 XOR operands. The five
stop cases must give a numeric `Setup_task` and no partial result. The
14-step `expanding_reads` case in the main table is the passing control
for the 15-step `visits_stop`. Both XOR lengths use odd multiplicities
of each source to keep their binary influence observable.
