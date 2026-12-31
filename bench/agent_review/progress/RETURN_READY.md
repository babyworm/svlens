# Source readiness after a destination take

[Sixteen labels](return_ready.json) cover eight versions of the repaired
Birch mailbox under free and periodic clocks. The [example contract](../return.yaml)
adds `return_ready: ready` to the transfer. The check can also run without
the three deadline fields.

## Property

Each destination edge (D) sampling `take` high must be followed by a
strictly later source edge (S) sampling `ready` high. Both clocks must
keep advancing. Samples use pre-update values. An earlier ready sample
cannot satisfy a later take. A second take leaves the first obligation
pending. A ready sample can coincide with acceptance of another word.

The inputs `offer`, `msg` and `allow` are free on every edge. In particular,
lowering `allow` after a take does not cancel this check. The property
concerns the next opportunity to send. Check payload integrity, the
[take deadline](README.md) and [eventual consumption](LIVENESS.md)
separately.

## Circuits and expected outcomes

* `birch` returns the receipt through two source registers. In both models
  the third S after a take can sample ready, even if no new offer arrives.
* `birch_return_lost` ties the first return stage low. The first take
  leaves the sender permanently blocked.
* `birch_return_sticky` latches the first high receipt. The first return
  succeeds. The second take needs a low receipt, which cannot propagate.
* `birch_return_live` and `birch_return_allow` gate ready with the current
  `msg[0]` and `allow`, respectively. Holding that input low permits
  starvation. Raising it can restore readiness.
* `birch_return_registered` gates ready with the previous S sample of
  `msg[0]`. From a held-low grant, the restoring input must precede the
  ready edge.
* `birch_return_order` toggles a bit on D and samples it on S. Ready
  requires equality with the previous S sample. Alternating D and S can
  starve the sender under free clocks. With 10 ns S and 13 ns D clocks,
  consecutive S edges recur, guaranteeing a ready sample after the receipt
  returns.
* `birch_return_no_take` never consumes a word. The check reports
  `unproven` because the trigger is unreachable.

## Independent labels

[return_ready.py](return_ready.py) uses the [Yosys netlist evaluator](liveness.py)
to enumerate all reachable register vectors and clock phases after one
common reset. Each enabled edge considers all 16 input combinations. The
free model permits either edge at each step. The periodic model considers
all 23 starting rotations of the noncoincident 130 ns schedule.

Each post-take state seeds the pending set. The search follows all steps
except S sampling ready. Reverse reachability from possible ready samples
identifies pending states with no exit. If any exist the label is
`blocked`. Otherwise a strongly connected component with internal edges
of both clocks admits `starvation`. All remaining cases with a reachable
take are `eventual`. A blocked state can also belong to a fair cycle,
so these state counts can overlap.

These variants share one mailbox and use two-state RTL. They exclude
later resets, coincident edges, jitter and metastability.

## Generated readiness conditions

The [CLI regression](../../../tests/test_cdc_mailbox_controls.py) also
uses `design("birch_return_mask000")` through `design("birch_return_mask255")`.
The mask is a truth table indexed by `4 * toggle + 2 * allow + msg[0]`.
Ready requires both the usual receipt match and a set bit at this index.

* If the low four bits are zero, the source cannot accept its first
  transfer. No take is reachable, so the result must be `unproven`.
* Otherwise, if the high four bits are zero, the first take leaves the
  source permanently blocked with the toggle high.
* If both halves have a set bit, each transaction has a way back to ready.
  Only mask 255 guarantees readiness on every fair continuation. All other
  masks in this group admit starvation.

These 512 clock and mask combinations overlap the named variants and
share their underlying RTL. Count them separately.

## Reproduce

Run from this directory with Python 3.10 or later and Yosys on PATH.
The reference run used Yosys 0.72+34 (f91aacab1).

```sh
work=$(mktemp -d)
python3 -B return_ready.py > "$work/results.json"
diff -u return_ready.json "$work/results.json"
python3 -B -c 'import return_ready; print(return_ready.design("birch_return_sticky"))' > "$work/design.sv"
```
