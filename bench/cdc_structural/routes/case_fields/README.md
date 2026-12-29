# Packed selectors in clock crossings

These 16 original circuits use ordinary `always_ff` processes on separate
clocks. A four-bit launch register `src` selects a constant for the scalar
receiver `q`. Every branch assigns the receiver, including the default.
All active paths therefore serve a control role.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog and Yosys.
The checker reuses the repository's simulation and synthesis helpers. It
does not invoke svlens.

```sh
python3 -B bench/cdc_structural/routes/case_fields/check_fields.py
```

[designs.csv](designs.csv) contains the source declaration and literal
SystemVerilog case items. The generator adds a zero default.
[labels.csv](labels.csv) provides independently written expectations.
`one_when` is a Python regular expression matched against the entire
four-character input, MSB first, using the alphabet `01xz`. For example,
`[1z][0z]..` accepts `10??` in a `casez`, including a Z in the selector.
The checker enumerates all 256 inputs for every circuit.

```python
from bench.cdc_structural.routes.case_fields.check_fields import cases

rtl, pins = next((rtl, pins) for name, rtl, pins in cases() if name == "slice_up")
assert pins == {1, 3}
```

All offsets count from the right end of the declaration. Offset 0 means
`src[0]` on `[3:0]` and `src[3]` on `[0:3]`. The complement of each set
within `{0, 1, 2, 3}` lists the negative labels.

| View passed to `cases` | What earns a positive label | Active offsets out of 64 |
| --- | --- | ---: |
| `proc` (default), `noopt`, `opt` | A synthesized path from the launch Q through a select or synchronous reset to the receiver | 36 |
| `settled` | Changing just this bit can change the binary RTL output | 34 |
| `four_state` | Changing just this bit can change RTL output with 0, 1, X or Z inputs | 37 |

## Controls and boundaries

* `high_up` and `high_down` have identical behavior, as do `sparse_up`
  and `sparse_down`. In contrast, `slice_up` and `slice_down` select
  different ends of the word. Their outputs differ on six binary inputs.
* `early_default` and `late_default` swap two overlapping keys. At
  `1100`, the earlier zero assignment blocks the one assignment only in
  `early_default`. The swap changes four binary and 64 total RTL vectors.
  Offset 3 participates only in the first order. `all_zero` has no live
  selector. Optimization replaces its receiver with a constant.
* The two exact words of `exact_group` and the two wildcard patterns of
  `mask_cover` each use a comparator bit that cannot change the settled
  binary output. The pin traces retain offsets 0 and 3 respectively.
* In `disjoint_default`, the keys are disjoint on binary inputs. With
  selector Zs, `z100` returns 0 and `z110` returns 1. Offset 1 participates
  only in the four-state RTL view. `casez_word` and `exact_word` agree
  on binary inputs but differ on 15 inputs containing Z.

## Reference checks

Icarus 12.0 replayed 4,096 RTL vectors. Yosys 0.72+34 (`f91aacab1`)
proved 256 binary samples after `proc`, starting with an unconstrained
receiver. The checker also traced each of the 64 candidate offsets at
`proc -noopt`, `proc` and `proc; opt`. It requires identical pin sets and
binary values at all three stages. All 768 binary netlist replays passed.

Each stage also replayed 3,840 inputs containing X or Z. The first two
stages differed from RTL on 1,890 of them and the optimized stage on
1,874. For `early_default` at `z100`, RTL sampled 0, the first two
netlists sampled X and the optimized netlist sampled 1. The checker
counts these differences separately. Pin reachability and settled
values alone cannot establish a timing violation or a CDC waiver.
