# Mailbox progress reference

[Eight labels](cases.json) cover four versions of the [review RTL](../rtl)
under two clock models. [reference.py](reference.py) builds the exact two-clock
sources in `design(name)`. Birch writes only on acceptance. Dune publishes
the staged word. Cedar is unchanged. The `birch_drop_zero` mutation matches
[the simulation regression](../test_drop_zero.py) and blocks even messages.

The [eventual consumption reference](LIVENESS.md) distinguishes a late
transfer from a permanent block or a repeatable wait with a possible exit.

## Property

One common synchronous active-low reset precedes all traffic. Each subsequent
event is one rising source or destination edge. All non-clock inputs except
reset may change at every event. Track a source acceptance while `allow` is
high. Cancel this obligation if `allow` goes low on any subsequent event.
Otherwise require a destination `take` by and including the first destination
edge for which **both** thresholds have been reached since acceptance.

* At least four subsequent source edges have occurred.
* At least six destination edges have occurred, counting the edge under test.

The [monitor](monitor.sv.in) tracks a single outstanding message. Check the
one-outstanding protocol and delivered data independently. This property
cannot require eventual consumption if a clock stops before the deadline.
It excludes jitter, simultaneous active edges and analog metastability.

The free model allows either domain at each step. The periodic model merges
10 ns and 13 ns edge times and allows all 23 starting rotations of the
noncoincident order. Dune can miss the deadline only in the free model.
For example, `SDDDDSSSSDD` accepts on the first S. Only the final two D
edges follow publication on the second S. A further D can complete the
transfer. The modified Birch can stall indefinitely in either model.

## Reproduce

Reading the labels needs no tools. Regeneration uses Python 3.10 or later
and `yosys` and `yosys-abc` on PATH. The reference run used Yosys 0.72+34
(f91aacab1) and ABC 1.01. Run from this directory.

```sh
work=$(mktemp -d)
python3 -B reference.py --artifacts "$work/runs" > "$work/results.json"
diff -u cases.json "$work/results.json"
```

Each output folder contains the original two-clock `design.sv` for evaluating
other tools. The formal harness in `check.sv` replaces the two clock triggers
with enabled updates on one event clock. This transformation relies on these
designs using clocks only as edge triggers. A SAT cover requires an eligible
acceptance. ABC PDR checks the deadline over all reachable states. For each
failure Yosys SAT searches for a shortest witness and writes `trace.vcd`.
`first_failure_edges` counts post-reset events including acceptance and the
deadline. Eleven is the earliest possible failure under the two thresholds.
A proof has a null length. An inconclusive tool run stops regeneration.
