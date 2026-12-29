# Crowded request prefixes

[prefix.sv](prefix.sv) collects 16 request columns from N word FFs
clocked by `src_clk`. Each column ORs one bit from every producer. A
separate scalar FF named `extra` contributes only to column 2. A loop
forms the running OR of the columns, starting at bit 0. The receiving
FF `top.q` runs on the independent `dst_clk`.

Each unmasked producer bit k reaches every prefix bit from k through
15. An output tap at t therefore reads only bits 0 through t. When
column 2 is blocked, bit 2 of every word and the entire `extra` FF
must be absent at the receiver.

## Labels

[check_prefix.py](check_prefix.py) exposes `cases()` and `pressure()`.
Each yields `(name, rtl, labels)`. A key in `labels` is an FF name relative
to `top`. Its value is a sorted tuple of `(source_bit, destination_bit)`
pairs. An empty tuple excludes the source FF entirely. [labels.csv](labels.csv)
fixes the producer count, observed destination, last contributing column
and any omitted column. The output selection in `one_hot` leaves the
active result at offset 6. The scalar taps capture at offset 0.

| Cases | Expected observation |
| --- | --- |
| head, middle, masked_middle, last | One-bit captures of 64, 225, 192 and 513 source bits respectively. |
| one_hot | Only bit 6 of a 16-bit receiver is active, with the same 225 sources as middle. |
| near | 30 words give 4,080 bit pairs. The additional FF contributes 14 for a total of 4,094. |
| all_mask, all_clip, all_mask_literal | 3,904 active bit pairs with column 2 removed by a constant AND, by an explicit zero or by the same AND with separate captures. |
| all, all_literal | 4,366 bit pairs reach the full register. The second form writes each bit separately. |

A count above 4,096 across a whole register need not exhaust the budget
for a single output. `all_literal` is the control for `all`. Both must
preserve every source and destination pair. Joining adjacent destination
ranges is valid only if it represents the same set of bit pairs.

`offset_all` shifts the whole capture by eight and writes zeros below it.
`deep_all` uses 128 launch words and needs more than one partition to
resolve all 17,422 pairs. The 256-word `wide_all` has 34,830 pairs.
Only bit 15 exceeds the single-bit limit. The lower 15 capture bits
must retain all 120 pairs per producer, plus 13 from the extra FF.

## Single-bit pressure controls

`pressure()` increases the producer count to 256. These single-bit forms read bit 15.

* `wide_mask` and `wide_clip` omit column 2. Both depend on 3,840 source
  bits. Counting one blocked marker per FF alongside the live bits adds
  257 entries and crosses the 4,096 limit even though the active bits fit.
* `wide_live` includes all 4,097 source bits at one receiver. Sampled
  evidence must remain marked partial unless all those bits are represented.

Each active FF is an unprotected data input to the receiver. Expect one
`Ac_cdc01` violation per active FF. An unchanged alert count cannot prove
that all bit routes were retained.

## Independent verification

Run with Python 3.10+ and Yosys on PATH.

```sh
python3 -B bench/cdc_structural/routes/crowded_prefix/check_prefix.py
```

The checker verifies each launch FF's input, both clocks, the extra
producer's connection to column 2 and each receiving D pin. Only OR
gates and zero constants remain after Yosys folds the constant masks.
Setting every other launch bit to zero allows each listed bit to change
the receiver independently. The 17 cases cover 94,152 bit pairs, 1,544
active FF pairs and seven absent FF pairs.

For quick graph-only comparisons with svlens, the options
`--data-hold-depth 1 --data-hold-bdd-nodes 256` bound unrelated
data-hold work. These labels do not grade data-hold outcomes.

The loop isolates the prefix pattern at lines 79–84 of
`hw/ip/prim/rtl/prim_arbiter_ppc.sv` in lowRISC OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. The producer bank,
constant masks and capture forms are synthetic. This fixture does
not model arbitration state, fairness or whole-chip reachability.
