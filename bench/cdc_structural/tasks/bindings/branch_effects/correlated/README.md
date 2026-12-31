# Correlated writes to a packed address

These 19 circuits check whether two opposite arms can select a given lane.
The true arm changes only sel[1] and the false arm changes only sel[0].
For example, if each arm clears its own bit, the address can never be 11.
Treating the bits as independent would invent a path to lane 3.

Six FFs launch (p, d, t, u, a1, a0) on src_clk. At dst_clk, saved starts
with four copies of u, then saved[sel] takes d. The bypass q always
captures u. The output snapshot captures the listed lane. All updates to
sel and saved use blocking assignments before the two capture statements.

## Exact judgments

The CSV covers all 228 FF pairs, including 51 data, 30 control and 147
absent pairs. The only source of q is u. Every snapshot can read u and
also reads d when a hit is possible. A hit means that snapshot takes d.
Each control listed below can change the hit decision on its own.
Every other source is absent. All live pairs cross clocks without a
synchronizer and have the raw alert label.

The initial address is {a1, a0} except in the three onehot modes.
An ordinary if selects its true arm only for p equal to one. In the
predicates below, P means that the true arm executes and R is the
retained bit, a0 for the true arm or a1 for the false arm.

| Mode | Captured lane | True high bit / false low bit | Hit predicate | Snapshot controls |
|---|---:|---|---|---|
| closed_high | 3 | 0 / 0 | never | none |
| closed_low | 0 | 1 / 1 | never | none |
| open_high | 3 | 1 / 1 | R is 1 | p, a0, a1 |
| open_low | 0 | 0 / 0 | R is 0 | p, a0, a1 |
| then_only | 3 | t / 0 | P and t and a0 are 1 | p, t, a0 |
| else_only | 3 | 0 / t | false arm and t and a1 are 1 | p, t, a1 |
| guard | 3 | ~p / p | never | none |
| runtime | 3 | t / t | t and R are 1 | p, t, a0, a1 |
| onehot_0 | 0 | 1 / 1 | never | none |
| onehot_1 | 1 | 1 / 1 | false arm | p |
| onehot_2 | 2 | 1 / 1 | true arm | p |

Only runtime uses if (!p), so its true arm requires p equal to zero.
An X or Z condition takes the false arm in either polarity. If an
address bit remains X or Z after the update, the store changes no lane.

The first seven modes use inline RTL. The remaining four each have
inline, automatic task and automatic function forms. Both routines update
the module variable sel. The function returns a discarded bit. An
independent comparison checks each routine against its inline counterpart.

The onehot modes start at 00. Exactly one bit becomes one, so the new
address must be 01 or 10. With inputs 010000 and 110000 the captures
(q, snapshot) in onehot_1 are 01 and 00. A tool that ignores the task
update drops both p and d at lane 1 and incorrectly replaces u with d
at lane 0.

## Independent checks

Run here with Python 3.10 or newer, Icarus and Yosys with Slang.

```sh
python3 -B test_correlated.py
python3 -B check_labels.py --save out
cd out/correlated_task_onehot_1
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

For each circuit the checker compares 4,096 four-state RTL captures
against the predicates, checks binary single-input flips and verifies
FF clocks and pin roles. Yosys proves all 64 binary captures with each
frontend and both netlists replay those inputs. Process lowering can
retain decoder inputs from an infeasible branch. The report lists
these under proc_only and tracks netlist X/Z differences separately.
The unit tests also inject two errors and require Icarus and both SAT
runs to confirm the changed outputs. These edits add no scored designs.

## Score an executable

From this directory, run the scorer with a path to svlens.

```sh
python3 -B score.py /path/to/svlens --save result.json
```

The scorer checks the frozen CSV before evaluating the same 228 FF pairs.
It reports warnings separately from network edges, including graph-only
paths and incorrect roles in the saved evidence. Use --extended-checks
and --deep-tasks individually or together. Add --strict to return a
nonzero status on disagreements or limited analysis. The independent
checks use no svlens output.

## Split arrivals

The [independent arrival experiment](arrivals/README.md) checks the same
19 circuits after five synthesis stages. It separates a source whose
copies can produce a pulse from a fixed input whose value enables one.
Those outcomes do not change the sampled-value labels above.
