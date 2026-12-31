# Masked column parity

[parity.sv](parity.sv) launches independent 64-bit words on `src_clk`.
It XORs each column across the words. Two parity checks select columns
and feed `top.q` on the unrelated `dst_clk`. No synchronizer is present.

[check_parity.py](check_parity.py) generates each circuit twice. The
`_mask` form uses a constant AND before reduction. The `_explicit` form
lists just the selected columns. Both have the same fixed bit labels.

## Expected connections

[labels.csv](labels.csv) defines the column indices of each output as
Python `range(start, stop, step)` values. A selected column k contributes
bit k of every source word. The optional FF `lane[31].extra.src` also
drives column 31.

| Pattern | Word FFs | Expected routes to the two output bits |
| --- | ---: | --- |
| below | 21 | Lower and upper halves, 1,344 bit pairs |
| halves | 22 | Lower and upper halves, 1,408 bit pairs |
| stripes | 22 | Even and odd columns, 1,408 bit pairs |
| gap | 22 | Omit columns 31 and 32. The extra FF has no edge. 1,364 bit pairs |
| overlap | 22 | Both checks include column 31 and the extra FF. 1,432 bit pairs |

`cases()` yields `(name, rtl, labels)` without invoking Yosys. The keys
are FF names relative to `top`. Each value is a sorted tuple of
`(source_bit, destination_bit)` pairs. An empty tuple means no edge.
The ten designs cover 220 active FF pairs, two absent FF pairs and
13,912 active bit pairs. Each active FF should have a data dependency
and one `Ac_cdc01` violation. Check the bit count and the displayed
examples independently of alert severity.

## Why the limit matters

For `halves_mask`, tracing the entire bus once per mask to record blocked
sources adds 2 × 64 × 22 entries to 1,408 live entries. That totals
4,224 entries. The same bookkeeping at 21 words totals 4,032. A 4,096
limit can therefore drop active bit examples at 22 words even when
all actual bit pairs fit. All ten examples should have complete maps.

`pressure()` supplies two additional controls with 65 words and 4,160
**live** bit pairs each. If the tool samples those routes, it must
retain the partial indication. Do not count a smaller route set as
complete just because all 65 source FFs still have warnings.

## Verify independently

Run with Python 3.10+ and Yosys on PATH.

```sh
python3 -B bench/cdc_structural/routes/parity/check_parity.py
```

The checker inspects launch data and clock bindings and traces each
capture D pin in Yosys. After constant folding the logic consists of
XOR gates. Combining their input sets by symmetric difference accounts
for repeated terms that cancel. This gives exact binary dependence on
the launch FF bits without input sampling. Unknown gates fail the check.

This original fixture isolates the masked XOR reduction pattern seen in
lowRISC OpenTitan revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`,
`hw/ip/prim/rtl/prim_secded_64_57_dec.sv` lines 17–23. The masks and
launch logic are synthetic. The labels cover the fixture only. They
do not establish whole-chip reachability or CDC timing.
