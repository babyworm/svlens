# Seven parity checks feeding one FF

[syndrome.sv](syndrome.sv) launches independent 64-bit words on
`src_clk`. Each bus column is the XOR of that bit across all words.
There are seven bands of nine columns and one unused column. Check j
takes bands j, j+1 and j+2 modulo seven. A final XOR combines the seven
checks before capture at `top.q` on the unrelated `dst_clk`.

Each selected source bit occurs **three times** among the seven checks.
Its contribution survives XOR reduction. An even number of occurrences
would cancel. The separate `spare` FF drives only the omitted column.

## Two different trace limits

| Designs | Words | Source-to-check pairs | Source-to-capture pairs |
| --- | ---: | ---: | ---: |
| direct, split, reverse | 24 | 4,536 | 1,512 |
| guard | 24 | 4,536 | 1,513 with payload |
| pressure, pressure_split | 66 | 12,474 | 4,158 |

Each count refers to one design. The first two groups fit a 4,096-entry
budget after projection to the capture bit. Tracing each check separately
and combining its contributions at the receiver can recover all evidence.
The last group exceeds 4,096 final pairs. Its non-positional inputs share
a capture bit, so their source offsets and paths can use compact records.
All 4,158 pairs must remain present, including every active bit of all 66
launch FFs.

## Cases and fixed labels

[check_syndrome.py](check_syndrome.py) exposes `cases()` for the eight
recoverable designs and `pressure()` for four large controls. Each yields
`(name, rtl, labels)`. The `_mask` variants use constant masks for the
seven checks. The `_explicit` variants list each selected column.

* **direct** reduces the seven-bit vector in the FF statement.
* **split** explicitly reads seven scalar check bits in the same reduction.
* **reverse** declares both packed vectors in ascending order and computes
  the reduction on an intermediate wire. The omitted source bit is 0.
* **guard** uses parity as a select. The separate `payload` FF drives
  the data input. Each word FF is control only.
* **pressure** and **pressure_split** repeat direct and split at 66 words.

[labels.csv](labels.csv) defines the source range with an exclusive stop.
The generated dictionary maps each FF name relative to `top` to
`(role, source_bits)`. All active bits reach destination offset 0.
Roles are `data`, `control` and `absent`. Each active FF should have one
`Ac_cdc01` violation. The bit map of a data word is a dependency.
The payload is aligned. Do not promote these reductions to register copies.

## Independent verification

Run from the repository root with Python 3.10+ and Yosys on PATH.

```sh
python3 -B bench/cdc_structural/routes/syndrome/check_syndrome.py
```

The checker verifies each launch D and clock pin, the spare FF's connection
and all seven sets of source bits in the Yosys netlist. It then verifies
the capture D and any mux data and select pins. XOR combines source sets
by symmetric difference. This checks exact dependence over independent
binary launch states and catches changes to intermediate masks even when
they cancel at the final XOR.

This original example isolates a reduction pattern in lowRISC OpenTitan
revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`,
`hw/ip/prim/rtl/prim_secded_64_57_dec.sv` lines 17–23 and 85.
The column groups and launch logic are synthetic. The labels do not
establish whole-chip reachability, error-correction behavior or CDC timing.
