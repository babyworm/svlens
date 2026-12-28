# Source acceptance before and after an RTL edit

The [22 cases](acceptance_edits.json) pair 11 edits with free and
periodic clocks. Each edit changes only the assignment to `accept`.
Use the same [source contract](../source.yaml) and clock model on both
sides. Only the Data_accept rule is scored here.

## Compare all three error types

`before` and `after` name the two designs. For each error in `modes`,
compare its `before` and `after` labels independently of which error
produced the shortest trace.

* `first` means some trace reaches this error without an earlier
  acceptance error.
* `dependent` means the error is reachable, but only after another
  acceptance error.
* `unreachable` rules out this error under the selected clock model.

The [generator](acceptance_edits.py) runs the [two state searches](ACCEPTANCE_MODES.md)
on each revision of the synthesized RTL. All nine designs advertise
ready after reset and permit a simultaneous offer. For these examples,
three unreachable errors therefore imply a nonvacuous acceptance proof.
A missing finding or an incomplete search provides no such proof.

The 66 comparisons include eight errors becoming reachable, eight
becoming unreachable and four changing whether an earlier error is
required. The other 46 labels stay the same. The examples reuse one
mailbox and overlap the [mask sweep](SOURCE_HANDSHAKE.md#generated-acceptance-predicates).
These counts cannot estimate failure rates in other designs.

## Edits worth checking

* Changing mask 020 to 016 prevents acceptance without ready. Changing
  016 to `birch_source_second` then removes acceptance without an offer.
  A missed acceptance remains after a successful transfer. Changing
  `birch_source_second` to `birch` removes the final error.
* Masks 020 and 084 have the same three reachable errors. Only 084
  permits a valid acceptance to occupy the slot before a second offer
  is accepted without ready. The reverse edit restores the dependency.
* Changing mask 196 to 016 eliminates the only reachable error and
  exposes two others. The whole rule still fails.
* Changing 084 to `birch_modes_shortcut` preserves the three labels
  while lengthening the shortest error-free prefix for acceptance
  without ready. Changing 020 to 021 also preserves all three labels.
  Changing `birch` to mask 192 keeps the correct handshake.

## Reproduce

Run here with Python 3.10 or later and Yosys on PATH. The reference used
Yosys 0.72+34 (f91aacab1). Each RTL file below defines the same top
module `birch`. Compile the two revisions separately.

```sh
work=$(mktemp -d)
python3 -B acceptance_edits.py > "$work/edits.json"
diff -u acceptance_edits.json "$work/edits.json"
python3 -B -c 'import acceptance_modes as am; print(am.design("birch_source_mask020"))' > "$work/before.sv"
python3 -B -c 'import acceptance_modes as am; print(am.design("birch_source_mask084"))' > "$work/after.sv"
```
