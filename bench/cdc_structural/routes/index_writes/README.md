# Masked register writes

Each design launches a two-bit payload `p` and a two-bit address `addr`
on `src_clk`. A second clock writes selected bits of the four-bit register
`q`. The 24 examples cover masked and unrestricted addresses, both packed
range directions, two-bit writes, overlapping assignments and full clears.

## Use the labels

The original RTL fragments and hand-written next-state tables are in
[labels.csv](labels.csv). The four `at` columns give the complete result
for binary addresses 00, 01, 10 and 11. Each word reads from local offset 3
to offset 0. Offset 0 is the rightmost bit of the declaration, so it is
`q[3]` for `q[0:3]`.

| Symbol | Captured value |
| --- | --- |
| `.` | Previous value of this bit |
| `L` | Payload bit 0 |
| `H` | Payload bit 1 |
| `0` | Constant zero |

For example, `two_bits` writes `q[(addr & 2'b10) +: 2] <= p`.
Addresses 00 and 01 produce `..HL`, while 10 and 11 produce `HL..`.
Only address bit 1 can change the result. Payload bit 0 can reach offsets
0 and 2. Bit 1 can reach offsets 1 and 3. The `disjoint` control implements
the same update with two separate writes.

From the repository root, Python 3.10+ can generate the complete corpus
and labels without running any EDA tool.

```python
from bench.cdc_structural.routes.index_writes.check_writes import cases, holds

rtl, pins = next((rtl, pins) for name, rtl, pins in cases() if name == "and_low")
assert pins["p"] == {(0, 0, "data"), (0, 1, "data")}
assert pins["addr"] == {(0, 0, "control"), (0, 1, "control")}
assert dict(holds())["and_low"][0] == {1, 3}
```

`cases(split=False, view="settled")` yields a name, standalone SystemVerilog
and the set of `(source Q offset, destination D offset, role)` triples for
each source. The complement within four source bits by four destination
bits is negative. With `split=True`, the launch FFs are `p0`, `p1`, `a0`
and `a1`, each with local offset 0. Empty sets are explicit negatives.
Roles follow the RTL use of the source as payload or address. A mapped
address path may use an AND gate instead of a mux select pin.

`holds()` gives the addresses at which each destination bit retains its
previous value for every payload and prior word. This is register feedback
on a single edge. The suite makes no assumption about how long a sender
keeps its data stable across a clock crossing.

## Independent checks

Run the original RTL with Icarus alone, or include Yosys with its Slang
frontend and simulate the mapped netlists too.

```sh
python3 -B bench/cdc_structural/routes/index_writes/check_writes.py --rtl-only
python3 -B bench/cdc_structural/routes/index_writes/check_writes.py
```

Icarus 12.0 checked all 256 binary combinations of address, payload and
previous word in each of 48 designs. The testbench launches the inputs,
deposits the old word into the capture FFs and then pulses the receiver
clock. It compares every capture with the table. Isolated bit flips test
both launch influence and retention of each old bit. Starting only at
zero would hide both address paths in `write_zero`.

Yosys 0.72+34 (`f91aacab1`) ran `read_slang`, `proc`, `techmap` and
`opt_expr`. The checker traces each receiver D back to source Qs and
feedback Qs. It identifies FFs by clock and pins. All 12,288 mapped
captures matched the corresponding RTL samples.

| View | Data | Control | Absent | Definition |
| --- | ---: | ---: | ---: | --- |
| `settled` | 68 | 69 | 247 | An isolated launch bit change can affect a captured bit |
| `mapped` | 80 | 71 | 233 | A pin path exists at this synthesis stage |

Counts cover the 24 distinct updates once. Of 384 address and destination
combinations, 218 retain the old bit. In `same_key` and `same_reverse`,
the later assignment always wins at the selected bit. The earlier payload
still feeds two muxes after mapping. The `mapped_extra` entries list these
payload-to-destination offsets as `i>j`. The `a` and `q` prefixes name
address and feedback paths. The counts above exclude receiver feedback.

The `+:` and `-:` examples include both declaration directions and a
nonzero lower bound. The two sliding writes can start at adjacent bits.
Offset 1 is overwritten at every binary address, but still has a mapped
feedback pin. Four additional payload paths and one address path survive
per sliding design as well. Synthesis choices can change such paths.
Neither view establishes a timing hazard or metastability.
