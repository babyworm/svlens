# Per-bit retention controls

[retention.sv](retention.sv) samples a 47-bit register on a second clock.
Each pad can select any one of 96 independently registered data sources.
The 4,512 possible source-to-bit routes exceed a 4,096-entry budget if a
tracer gathers them all before resolving the loop index. Each individual
capture has just 96 candidate data sources.

[labels.csv](labels.csv) fixes the destination offsets for pad control
registers. Offset zero means the rightmost bit of the packed receiver.
For example, `q[0]` has offset 46 when declared as `[0:46]`.

| Pattern | Capture | Mode, status and selector at pad k | Enable at pad k |
| --- | --- | --- | --- |
| pins | Write on the pad trigger | k | k |
| ascending | Ascending receiver range, descending loop and inverted trigger | 46 − k | 46 − k |
| crossed | Read the opposite pad | 46 − k | k |
| shared | Use only pad 0's trigger | k | All 47 bits for k = 0, absent otherwise |

[check_retention.py](check_retention.py) provides `cases()`. It yields
`(name, rtl, labels)` for each `_loop` and `_literal` form. Each label
maps a source name relative to `top` to `(role, destination_offsets)`
at `top.q`. The roles are `data`, `control` and `absent`. The shared
`sleep_q` controls all bits. Each `g_src[i].src` can supply data to
all 47 bits. The receiver's own feedback is excluded.

Each design has 285 labeled sources. The two shared-trigger designs each
include 46 absent enables. All eight designs should preserve 96
`Ac_cdc01` violations for the unprotected source FFs, with no partial
trace at the receiver. A correct alert count alone misses wrong bit maps.

## Independent checks

Run from the repository root with Python 3.10+ and Yosys on PATH.

```sh
d=bench/cdc_structural/routes/retention
python3 -B "$d/check_retention.py"
```

The checker reads Yosys FF pins before dead code elimination. It verifies
clocks, input bindings and reset wiring, then walks each receiver D bit.
A path through a mux select or variable bit index is control. Every bit
of a multi-bit control must have the expected footprint. The checker also
runs `equiv_status -assert` for each loop and its literal expansion after
applying the same `async2sync` conversion to both. This checks digital
logic equivalence under that conversion. It does not test reset release
timing or metastability.

## Earlgrey controls

The original circuits isolate the MIO retention pattern in lowRISC
OpenTitan revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
[check_pinmux.py](check_pinmux.py) checks the source cut and scores a
separate full-chip report. Either option works on its own.

```sh
python3 -B "$d/check_pinmux.py" --opentitan bench/opentitan/.ot-src
python3 -B "$d/check_pinmux.py" --report results/cdc_report.html
```

The source check verifies file digests, then matches 188 register instances
to their `reg2hw` fields in
`hw/top_earlgrey/ip/pinmux/rtl/autogen/pinmux_reg_top.sv`. It takes the
guarded writes and combinational expressions from `hw/ip/pinmux/rtl/pinmux.sv`
lines 288–293 and 334–356. Yosys evaluates those cones with the local FFs
and a common padded peripheral bus from the fixture. The two 47-bit
receivers, `mio_out_retreg_q` and `mio_oe_retreg_q`, each use four local
control fields per bit.

The report check expects one control-only edge per field and receiver,
a route example and a single map to the matching bit. A partial flag or
missing example fails the check even when the displayed map is correct.
These two counts can overlap the map counts. Missing and duplicate pairs
remain in the 376-pair denominator.

These 376 local labels cover the pad controls up to the next FF boundary.
They do not classify the chip's external peripheral crossings, prove
reachable configurations or establish data-hold timing.
