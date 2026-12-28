# Eventual mailbox consumption

[Ten labels](liveness.json) ask whether a continuously permitted transfer
eventually completes when both clocks keep running. The [deadline test](README.md)
asks a different question. For example, Dune can exceed the free-clock
deadline while still guaranteeing eventual consumption.

The [recovery examples](RECOVERY.md) test how to leave a waiting loop
without withdrawing permission, including a case requiring a different
free-clock schedule.

## Property and outcomes

One common synchronous reset precedes traffic. Exactly one clock rises at
each subsequent event. Before the monitored source acceptance, all traffic
is unrestricted. Start a pending obligation when the source accepts with
`allow` high. Cancel it if `allow` is low on any event. A destination edge
with `take` high completes the obligation. Each input can change on every
event. The only fairness assumption is that each clock rises infinitely
often. In particular, there is no fairness assumption on message bits.

The labels apply to each design and clock model, in order of precedence.

* `blocked` means a reachable pending state has no possible continuation
  to a take with permission held high. In `birch_drop_zero`, an accepted
  even word keeps the low payload bit at zero while waiting for a take.
* `starvation` means all pending states have some path to a take, yet a
  fair infinite execution can avoid it. In `birch_starve`, the receiver
  tests the current input `msg[0]`. Holding it low prevents consumption.
  Raising it can permit consumption without changing the stored word.
* `eventual` means every continuously permitted offer is consumed on
  every fair execution. The three repaired or preserved mailboxes have
  this label in both clock models.

Check payload integrity, deadlines and physical CDC safety separately.
These labels cover two-state RTL and exclude coincident edges after reset,
analog metastability and later resets.

## Independent reference

[liveness.py](liveness.py) uses [reference.design](reference.py) for four
designs and adds the live-input mutation. Yosys synthesizes the two-clock
RTL to a JSON netlist of positive-edge flops, AND gates and inverters.
A Python evaluator requires a definite reset value for every FF even
with unknown prior values and inputs. It enumerates all 16 combinations
of offer, two message bits and allow on each enabled clock edge, using
the old Q values for simultaneous updates.

For free clocks, either edge is enabled. For periodic clocks, source and
destination periods are 10 ns and 13 ns. Merging edge timestamps over
130 ns gives a 23-event cycle. All 23 starting rotations are allowed.

`reachable_states` counts distinct reachable FF vectors with clock phase.
`pending_states` counts those reachable from a permitted acceptance without
a subsequent take or permission drop. The evaluator rejects links allowing
another acceptance while pending and checks that an eligible acceptance
is reachable. Reverse reachability from permitted takes identifies
`blocked_states` by exclusion. In the graph of pending steps, a strongly
connected component containing internal edges of both clocks allows a fair
infinite walk. `fair_cycle_states` counts states in such components, excluding
states leading to them. These counts can overlap with blocked states.
The ten cases reuse five designs and cannot estimate population prevalence.

The regression also generates `birch_mask00` through `birch_mask15` to
exercise every Boolean guard on the stored and live low bits. Guard bit
`2 * payload[0] + msg[0]` selects whether a ready receiver may take. If
either stored value disables both live inputs, a block is reachable. If
all four bits are set, consumption is guaranteed. Every other mask admits
starvation with an exit. These 32 clock and mask combinations overlap the
named examples and are counted separately.

## Reproduce

Reading the labels requires no tools. Regeneration uses Python 3.10 or
later and Yosys on PATH. The reference used Yosys 0.72+34 (f91aacab1).
Run from this directory.

```sh
work=$(mktemp -d)
python3 -B liveness.py > "$work/results.json"
diff -u liveness.json "$work/results.json"
python3 -B -c 'import liveness; print(liveness.design("birch_starve"))' > "$work/design.sv"
```

The evaluator supports only the small gate set above. A tool version that
emits other cells requires review before it can regenerate labels.
