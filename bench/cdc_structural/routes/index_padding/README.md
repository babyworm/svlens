# Padding in dynamic row writes

A two-row packed array gets a full default in `always_comb`. An indexed
write then replaces one four-bit row. When the padding bit equals its
default, the index may have no influence on that bit. Earlier writes,
later overwrites and conditions can change that conclusion.

These 12 original examples isolate behavior seen in the
[Earlgrey word selection cases](../../../opentitan/word_index/README.md).
The circuits are standalone and require no OpenTitan checkout. Unlike
the [storage examples](../storage/README.md), unselected bits here start
from a combinational default on every evaluation.

## Use the corpus

```python
from bench.cdc_structural.routes.index_padding.check_padding import cases

rtl, pins = next((rtl, pins) for name, rtl, pins in cases() if name == "zero_match")
assert pins["value_q"] == {(0, 0, "data"), (1, 1, "data"), (0, 4, "data"), (1, 5, "data")}
assert pins["idx"] == {(0, j, "control") for j in (0, 1, 4, 5)}
assert pins["en"] == pins["prior"] == set()
```

Each tuple gives a case name, SystemVerilog module `top` and sets of
`(source Q offset, destination D offset, role)` by source FF. The five
source bits launch on `src_clk` and `q[7:0]` captures on `dst_clk`.
Offsets 0–3 belong to row 0, offsets 4–7 to row 1. The role describes
the source's use in RTL. All omitted pairs in this 5 × 8 grid are negative.

[labels.csv](labels.csv) contains the blocking assignments and two
independently written forms of the expected result.

* `at00` through `at11` give the word from bit 7 to bit 0 for
  `{en, idx}`. The symbols `L`, `H` and `P` denote `value_q[0]`,
  `value_q[1]` and `prior`. Digits are literal bit values.
* Each digit in `value0`, `value1`, `idx`, `en` and `prior` names a
  destination offset affected by that source. Preserve leading zeros.
  A dash means no destination. `mapped_extra` lists additional pin paths.

## Controls

* `zero_match` and `one_match` share selection paths. In `zero_flip`
  the padding differs from the default at every padding bit.
  `one_partial` moves the payload and changes only one padding bit.
  `mixed_rows` gives the two rows different initial constants.
* `guard` controls the indexed write. `guarded_default` controls the
  earlier full assignment and makes every bit sensitive to the index.
* `prior_bit` changes one bit before selection. `last_bit` and `last_word`
  overwrite a bit and a row after selection.
* `overwrite` writes the same indexed row twice. The second write wins
  for every input. The mapped circuit still has paths from `idx` to
  offsets 2, 3, 6 and 7 and from `prior` to offsets 0, 1, 4 and 5.
  In `twice_control` the second write is conditional, so the earlier
  value can affect the capture.

## Verify independently

Run from the repository root with Python 3.10+, Icarus Verilog and
Yosys with Slang. The verifier does not invoke svlens.

```sh
python3 -B bench/cdc_structural/routes/index_padding/check_padding.py
```

Icarus 12.0 checked all 32 binary launch patterns on each original RTL
and each mapped netlist, for 384 captures per implementation. Every
capture matched the table. The checker flips one source bit at a time
to recover the settled pairs. It also traces each mapped receiver D to
the launch Qs, identifying surviving launch FFs by their clock and D
input. Yosys 0.72+34 (`f91aacab1`) used `read_slang`, `proc`, `techmap`,
`opt_expr` and `opt_clean`. Later optimization can move a control onto
a synchronous reset pin or remove a constant destination.

| API | Positive | Absent | Criterion |
| --- | ---: | ---: | --- |
| `cases()` or `cases(view="mapped")` | 150 | 330 | Gate path to a D pin at this mapping stage |
| `cases(view="settled")` | 142 | 338 | Isolated source change affects the binary capture |

Only `overwrite` differs. The extra gate paths do not establish a
timing hazard. These tests do not model metastability or data-hold.
