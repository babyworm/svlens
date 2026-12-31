# Earlier nonblocking writes and task calls

An earlier `snapshot <= p` can look like a real crossing when an analyzer
misses the task that overwrites it. These examples check both the
missing paths and the stale path on the same destination clock edge.

## Run the independent checks

From the repository root, use Python 3.10+, Icarus Verilog and Yosys.
Omit `--sat` to run the four-state RTL checks alone.

```sh
python3 -B bench/cdc_structural/tasks/bindings/predecessors/check_labels.py --sat
```

[check_labels.py](check_labels.py) exports `cases()` for the eleven scored
designs and `controls()` for the three separate controls. Each case holds
standalone SystemVerilog in `rtl`, receiver expressions in `values` and
per-source roles in `roles`, `pin_roles` and `stage_roles`. The checker uses
[the shared replay and proof code](../actuals/check_labels.py). The labels
can be verified without svlens.

## Expected paths

Two independent one-bit launch FFs, `p` and `t`, use `src_clk`. The caller
and the automatic task schedule their writes in one process on `dst_clk`.
Both task arguments are by-value inputs. Both receiver FFs take the last
value scheduled for them.

```systemverilog
always_ff @(posedge dst_clk) begin
    snapshot <= p;
    receive(p, t);
end
```

Each `_stale` example uses the schedule above. Its partner omits only the
first write. [The labels](labels.csv) are identical for both schedules.

| Destination | Role of p | Role of t | Sampled RTL value |
| --- | --- | --- | --- |
| q | data | control | p when t is exactly 1, otherwise 0 |
| snapshot | absent | data | t |

The four task bodies use a direct `if`, a scalar temporary with a default,
an ascending packed temporary with one conditional bit write, or a
`case` with a default. In the packed form the task updates `v[0]` while
`v[1]` keeps the copy of `t`. The forced-selector proofs change only the
guard, keeping this separate data use of `t` live.

Three single-write task bodies isolate the overwrite decision.
`pred_single_keep` schedules `q <= p` before calling a task that clears
`q` only if `t` is 1. A single write in a task can still be conditional.
`pred_single_swap` exchanges both sources. In `pred_single_drop` the
unconditional task write replaces the old schedule for every input.

[Controls](controls.csv) distinguish three ways an implementation can
get the right result by accident.

* `pred_reversed` schedules the caller write last. Only `p` drives `snapshot`.
* `pred_keep` schedules the caller write first. The task clears `snapshot`
  only when `t` is 1, so `p` supplies data and `t` controls the choice.
* `pred_swapped` exchanges the launch arguments and the earlier source.
  Now `p` controls `q`, `t` supplies its data, and only `p` drives `snapshot`.

## Verification scope

The reference run with Icarus 12.0 and Yosys 0.72+34 (`f91aacab1`) checked
224 four-state RTL vectors, 160 binary SAT proofs and 168 binary netlist
vectors across the fourteen designs. All 50 pair roles stayed the same
after `proc -noopt`, `proc` and `proc; opt`.

Across the scored set, outputs differed from RTL on 56 inputs with X or Z
after either `proc -noopt` or `proc` and on 48 after `proc; opt`. All three
stages differed on 18 inputs in the controls. For example, in `pred_direct`, `{p,t}=1x`
gave `{q,snapshot}=0x` in RTL, `xx` after `proc`, and `1x` after `proc; opt`.
The checker records these differences separately. It requires exact
four-state results for RTL and binary agreement for synthesized circuits.
The labels describe sampled logic and pin reachability. They make no
claim about physical timing.
