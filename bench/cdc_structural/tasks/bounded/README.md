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

`cases(boundaries=True)` reads [boundaries.csv](boundaries.csv). The
seven additional designs include three recoverable and four over-budget
calls. Their eight active remote pairs include five that still need
coverage notices. The comparison checks the JSON diagnostics and the
interactive report's FF edges in both normal and extended modes.

* `swap_block` surrounds each of 11 swaps with a sequential block.
  Only `t` reaches the receiver.
* `swap_before` and `swap_exact` use 123 and 124 forwarding calls. The
  receiver also needs four statements for the list, declaration, local
  copy and nonblocking assignment. With 125 calls, `swap_over` reaches
  the 128-statement limit before scheduling the assignment.
* `swap_exhaust` uses all 128 statements before entering the receiver.
  When its implicit statement list has no source location, the notice
  must still identify the receiver's declaration and the outer call.
* `computed_actual` passes a bitwise inversion at each call. It reaches
  the depth limit because the arguments require computation.
  `receiver_limit` passes its inputs unchanged and reaches the depth
  limit inside the final XOR expression. Both need the original caller
  and the actual stop location.
