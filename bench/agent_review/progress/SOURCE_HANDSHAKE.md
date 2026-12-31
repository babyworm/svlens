# Source readiness and acceptance

[Twenty cases](source_handshake.json) exercise the two source checks on ten
variants of the repaired Birch mailbox under free and periodic clocks.
The [example contract](../source.yaml) binds `return_ready` to `ready` and
`source_offer` to `offer`. The contract assumes one outstanding word.
A source with another buffer slot may legitimately advertise more space.

## Independent obligations

Sample signals before updating the registers on each rising edge. A source
edge (S) with an actual acceptance sets the pending bit. A destination edge
(D) with a take clears it. Lowering receiver permission never clears it.

* `ready` labels Data_ready. Reporting ready on S while pending is
  `early_ready`, even when there is no offer. Otherwise a proof requires
  a reachable acceptance.
* `accept` labels Data_accept. On every S, acceptance must equal
  `ready && offer`. Rejecting an offered word while ready is
  `missed_accept`. Accepting with offer low is `accept_without_offer`.
  Accepting with offer high and ready low is `accept_without_ready`.
  Otherwise a proof requires a reachable ready offer.

A violation takes precedence over an unreachable proof trigger. A missing
trigger without a violation gives `unproven`. A [return to ready](RETURN_READY.md)
after each take cannot rule out premature readiness or rejection at the
next opportunity.

## Variants

* `birch` is the positive control.
* `birch_source_early` advertises ready when offer is low, even with a
  pending word. Its internal acceptance gate still protects the slot.
* `birch_source_both` always advertises ready but accepts only when free.
  Both rules can fail on the second S. Each rule has its own witness.
* `birch_source_order` adds an early ready indication on the first S
  after acceptance if the destination request has propagated and offer
  is low. In the free model, S,D,D,S exposes it. At 10 ns S and 13 ns D,
  two D edges cannot occur between consecutive S edges.
* `birch_source_miss` rejects offers with low message bit zero.
  `birch_source_second` accepts the first word and rejects the next
  opportunity after the receipt returns.
* `birch_source_no_offer` can accept on the low message bit alone.
  `birch_source_no_ready` gates advertised readiness on that bit while
  still accepting a request into a free slot.
* `birch_source_idle` never asserts ready or accept, so neither property
  gets its proof trigger. `birch_source_reject` advertises ready but never
  accepts. It violates Data_accept and leaves Data_ready unproven.

## Independent reference

[source_handshake.py](source_handshake.py) synthesizes the original
two-clock RTL with Yosys and searches the resulting state graph in breadth
first order. Each state includes the FF vector, clock phase and pending
bit, initially clear after one common reset. On every legal edge the
evaluator enumerates all 16 combinations of offer, two message bits and
allow. The source samples ready and accept together on each transition.
The free model permits either edge. The periodic model tries all 23 initial
rotations of the noncoincident 130 ns order. See the [clock assumptions](LIVENESS.md).

`reachable_states` counts distinct states. `ready_edges` and `accept_edges`
give the shortest post-reset witness lengths including the failing edge,
or null without a violation. The generator rejects examples with several
kinds of acceptance failure to keep each label unambiguous. The variants
share a design and are unsuitable for estimating population prevalence.

## Generated acceptance predicates

Use `design("birch_source_mask000")` through `design("birch_source_mask255")`
to exercise every acceptance function of ready, offer and the low message
bit. The mask is indexed by `4 * ready + 2 * offer + msg[0]`. Mask 192
implements the exact handshake. Every other mask fails on the first
source edge or on a second source edge while the slot is occupied.

Different inputs can expose different failures at the same minimum depth.
For generated masks, `analyze` returns all shortest acceptance failure
types in `accept_ties`. Compare a candidate against that set and the
minimum length. The single `accept` value depends on enumeration order.
The named labels above have no such ambiguity.

The [per-mode labels](ACCEPTANCE_MODES.md) also cover failures that
appear later. They distinguish errors that can occur first from errors
that require an earlier acceptance failure.

Run the [CLI sweep](../../../tests/test_cdc_mailbox_controls.py) from
the repository root with a built svlens. These generated conditions share
the same underlying design and overlap the named examples.

```sh
python3 -B tests/test_cdc_mailbox_controls.py build-release/svlens -k source_accept_truth_tables
```

## Reproduce

Run in this directory with Python 3.10 or later and Yosys on PATH.
The reference used Yosys 0.72+34 (f91aacab1).

```sh
work=$(mktemp -d)
python3 -B source_handshake.py > "$work/results.json"
diff -u source_handshake.json "$work/results.json"
python3 -B -c 'import source_handshake as sh; print(sh.design("birch_source_second"))' > "$work/design.sv"
```
