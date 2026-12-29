# Constant bits in an indexed read

Each example launches four data bits and two address bits on `src_clk`.
A scalar receiver samples `data[index]` on `dst_clk`. The 16 selectors
each have a packed implementation and a version with six independent
launch FFs. The latter lets a pair-level checker report an unused bit
as an absent FF pair.

The [storage orientation examples](../storage/orientation/README.md)
cover two-dimensional memories and reset fields. Here the address comes
from FFs and each address bit has its own control label.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog and Yosys.
The checks use the repository's simulation and synthesis helpers and
do not invoke svlens.

```sh
python3 -B bench/cdc_structural/routes/index_masks/check_masks.py
```

```python
from bench.cdc_structural.routes.index_masks.check_masks import cases

rtl, pins = next((rtl, p) for name, rtl, p in cases() if name == "and_even")
assert pins == {"data": {0, 2}, "addr": {1}}
```

[check_masks.py](check_masks.py) exports `cases(split=False, view="mapped")`.
Each tuple holds the case name, standalone RTL and a dictionary mapping
launch FFs to local Q offsets that reach `q.D`. `data` contributes data
and `addr` contributes control. With `split=True`, the keys are `d0`
through `d3` and `a0` through `a1`. Each value is `{0}` or an empty set.
For example, `and_even` has no path from `d1`, `d3` or `a0` in this view.

## Three views of the same read

[labels.csv](labels.csv) records the index expression, declaration range
and four expected data offsets for binary addresses 00, 01, 10 and 11.
The offsets count from the right end of the declared vector. On
`data[0:3]`, local offset 0 is `data[3]`. The `addr` column lists address
bits whose isolated toggle can change the selection. The remaining
columns describe attached data pins at two synthesis stages.

Each view labels 96 launch-bit to receiver pairs per implementation.

| View | Data | Control | Absent | Criterion |
| --- | ---: | ---: | ---: | --- |
| `proc` | 55 | 15 | 26 | Pins attached to the Yosys word-level selector |
| `mapped` | 35 | 15 | 46 | Mux paths after `proc; techmap; opt_expr; opt_clean` |
| `settled` | 33 | 15 | 48 | Isolated bit changes that can affect a binary sample |

A Yosys `$shiftx` cell can have all four data pins connected even with
a constant address bit. Mapping the cell to muxes removes unreachable
inputs. In `signextend`, the address is 00 or 11 because its two bits
are copies of the same sign bit. Muxes still have paths from offsets 1
and 2. Those paths have no settled binary influence. These distinctions
matter when comparing a graph, a functional result and a CDC finding.

## Controls

* `and_low` and `narrow` agree, as do `and_even` and `concat_even`.
  `shift_left` keeps the same data offsets as `and_even` but changes the
  live address bit from 1 to 0.
* `and_low` and `or_high` use the same address bit and opposite halves
  of the data. `ascending` reverses the declaration and matches
  `inverted_mask`.
* `forced_low`, `forced_high` and `literal` exclude both address bits.
  `open` and `inverted` keep every pin and reverse the selection order.

## Independent checks

The original circuits and lookup tables were written for this suite.
Icarus 12.0 replayed all 4,096 four-state inputs for each implementation
of each selector. The checker requires every RTL sample to match the
lookup table. For these expressions, an unknown address bit leaves the
read deterministic if all its binary completions select the same lane.
Otherwise the RTL reads X.

Yosys 0.72+34 (`f91aacab1`) proved 2,048 binary samples with unconstrained
initial FFs. The first transition loads the launch FFs and the next
captures their selected value. The verifier also traces synthesized
pins through the receiver D back to each source Q, identifying each
source by its input and clock. It checks which isolated bit flips can
change the output on both netlists and on the original RTL.

All 131,072 `proc` samples matched RTL. The mapped circuits agreed on
every binary input and differed on 9,312 inputs containing X or Z.
For example, `and_low` with `ain=0x` and `din=0000` returns X for a
dynamic RTL read. The mapped mux returns 0 because both inputs are 0.
The verifier records these differences separately. The labels do not
establish physical delay or metastability.

## Module boundary checks

[check_ports.py](check_ports.py) puts the same launch and capture FFs
in separate modules. The input is selected at the receiver port, in
a continuous assignment, or at the input of an intervening relay.
Both bus and single-bit drivers use the same 16 index expressions.
Run `python3 -B bench/cdc_structural/routes/index_masks/check_ports.py`
to verify all 96 instances after flattening the hierarchy. It also
simulates the original hierarchical RTL before comparing the pins.

Each capture has six candidate input pins, including the two address
bits. For the relay design, check the relay input independently too.
A row naming the entire address bus cannot identify which selector bit
reaches the input. Score it separately from an exact bit match.
