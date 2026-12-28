# Shortest traces for each acceptance failure

[Fourteen labels](acceptance_modes.json) cover seven variants of the
[single-slot source](SOURCE_HANDSHAKE.md) under free and periodic clocks.
Use the [source contract](../source.yaml). The source samples ready, offer
and accept together before each source edge updates the registers.

## Reading a label

Each entry in `modes` asks how soon a specific Data_accept error can
occur. The three conditions are mutually exclusive on one edge.

* `missed_accept` requires ready and offer high with accept low.
* `accept_without_offer` requires accept high and offer low, including
  when ready is also low.
* `accept_without_ready` requires accept and offer high with ready low.

`edges` counts the shortest path from reset to that failure, including
all source and destination events through the failing edge and excluding
reset. `clean_edges` counts the shortest path with no earlier Data_accept
error of any type. Other rules, including Data_ready, do not constrain
either prefix.

A null `edges` means that mode is unreachable in the specified model.
A finite `edges` with null `clean_edges` means an earlier acceptance
error is necessary. When both lengths exist, the error can occur first,
even if the shortest unrestricted witness passes through another error.
The lengths describe reachability only. A proof of the full handshake
also requires a reachable ready offer.

## Examples

* `birch` is the repaired control. `birch_source_second` misses an offer
  after the first word has been consumed and acknowledged.
* Mask 016 permits two different first-edge failures. Mask 020 also
  permits acceptance without ready, but the sender can only become busy
  by accepting without an offer. Mask 084 allows that same busy state
  after a valid acceptance.
* `birch_modes_late` can accept without an offer immediately. It can
  independently miss a later offer at event 7 under free clocks or
  event 10 under periodic clocks.
* `birch_modes_shortcut` accepts a busy offer when the stored low bit
  is high. Accepting without an offer can set that bit on the first
  edge and expose the busy acceptance on the second. A legal first
  acceptance requires the low bit to be zero. The sender must complete
  the first transfer before legally storing a one. The shortest clean
  path to acceptance without ready takes 8 events under free clocks
  and 12 events under periodic clocks.

## Independent enumeration

[acceptance_modes.py](acceptance_modes.py) synthesizes the two-clock RTL
with Yosys. It searches the FF values and clock phase in breadth-first
order, considering all 16 primary input combinations at each event.
One search follows every transition. The second records failing transitions
but never expands their successors through that edge. Starting with fresh
visited sets lets the second search find longer legal routes to a state.
The [same clock and reset model](SOURCE_HANDSHAKE.md) applies throughout.

The optional sweep covers [all 256 acceptance masks](SOURCE_HANDSHAKE.md#generated-acceptance-predicates)
under both clock models. Among 512 cases, 510 have a violation, 438 have
multiple failure types and 306 have a tie for the shortest failure.
Across the 1,536 case and mode combinations, 1,200 are reachable. Of these,
1,128 can occur first and 72 require an earlier acceptance error.
These generated predicates reuse the same circuit. The counts describe
this sweep and overlap the named cases.

## Reproduce

Run here with Python 3.10 or later and Yosys on PATH. The reference used
Yosys 0.72+34 (f91aacab1). The sweep prints all 512 labels separately.

```sh
work=$(mktemp -d)
python3 -B acceptance_modes.py > "$work/named.json"
diff -u acceptance_modes.json "$work/named.json"
python3 -B acceptance_modes.py --sweep > "$work/sweep.json"
python3 -B -c 'import acceptance_modes as am; print(am.design("birch_modes_shortcut"))' > "$work/design.sv"
```

See [paired RTL edits](ACCEPTANCE_EDITS.md) for examples where a change
removes one error and exposes another.
