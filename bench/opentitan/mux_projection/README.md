# Independent FF path check for Earlgrey

[check_projection.py](check_projection.py) compares the directed FF pairs
in two svlens CDC HTML reports with a flattened Yosys JSON netlist. It checks
both removed pairs and retained controls. Investigate a removed pair with
a Yosys candidate first, since it may indicate a lost dependency.

## Run

Use two reports for the same top, source checkout and configuration. Prepare
the [Earlgrey file list](../README.md) at OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. The source locations, widths
and array layouts are specific to that revision. From the repository root,
generate the netlist once with Yosys and the Slang plugin. Reuse it for
later comparisons against the same RTL.

```sh
mkdir -p build/ff-audit
yosys -m slang -p 'read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f; flatten; write_json -noscopeinfo build/ff-audit/net.json'
d=bench/opentitan/mux_projection
python3 -B "$d/check_projection.py" before/cdc_report.html after/cdc_report.html \
  build/ff-audit/net.json > build/ff-audit/comparison.json
python3 -B -m unittest discover -s "$d" -v
```

The comparison takes three explicit input paths and needs only the standard
Python library and repository helpers. `--examples N` limits examples per
group and reason. The tests use small in-memory designs. Keep HTML and
generated netlists outside the benchmark directory.

## Interpret the JSON

Each directed source and destination name pair counts once. A different
node order does not change the pairing. `removed_missing` and
`removed_partial` had no path example in the first report. The latter
had the partial-trace flag. `removed_traced`, `retained` and `added`
identify the other changes. The `_cross_domain` counts are subsets
based on reported domain names, so do not sum them into the totals.

The top-level `pairs`, `details` and `examples` keep the original D/EN
comparison. Their `absent` counts include sources that feed only an
asynchronous pin.

| Outcome | Meaning |
| --- | --- |
| `candidate` | At least one sender Q bit is in the conservative fan-in of a receiver D or enable pin. |
| `absent` | None of the matched Q bits occurs in that fan-in. |
| `unknown` | A binding or the logic cone could not be checked. Exclude from the comparable count. |

The comparable count is `candidate` plus `absent`. Missing JSON counts
are zero. `details` separates exact hierarchical matches, matches through
enclosing generate scopes, and explicit slices. Bindings require matching
width, RTL file and line, clock connection and edge, and FF pin direction.
The checker excludes duplicate names or pairs, overlapping Q bindings,
incompatible endpoints, unsupported logic and storage mapped to memories.
For example, counting an entire Flash read buffer as the launch for
`out_o.data` would also include the address and validity bits.

## Asynchronous pins

`async_on_d_en_absent` rechecks each D/EN `absent` pair once. Its
`pairs`, `details` and `examples` use the same grouping. The three
outcomes in each group sum to the top-level `absent` count for that group.
The checker skips D/EN candidates and unknowns in this second pass.

| Cell, including its enabled variant | Shared input | Per-bit inputs |
| --- | --- | --- |
| `$adff`, `$adffe` | `ARST` reset | |
| `$aldff`, `$aldffe` | `ALOAD` load control | `AD` load value |
| `$dffsr`, `$dffsre` | | `SET`, `CLR` |

For example, `candidate/exact/ALOAD` identifies a path to the load
control. `candidate/exact/AD` identifies a path to the load value of
a matched bit. If one source reaches both pins, the pair counts once
under `candidate/exact/ALOAD+AD`. A neighboring bit's `AD`, `SET` or
`CLR` does not apply to the matched bit. The checker reports `unknown`
when the asynchronous pin layout is invalid or its fan-in cannot be
checked. With no matching path, including cells with no asynchronous
pins, the result is `absent`.

A load control can implement an asynchronous reset to a constant. A path
to that control explains why a pair may appear in the graph despite a
negative D/EN check. The pin alone does not establish a CDC violation.

## Slice bindings

The slice rules use these OpenTitan RTL declarations.

* `hw/ip/flash_ctrl/rtl/flash_phy_pkg.sv` lines 60–80 define the packed
  fields of `rd_buf_t` and `rd_attr_t`. An overlapping whole-register
  binding still makes a field ambiguous.
* `hw/vendor/lowrisc_ibex/rtl/ibex_icache.sv` lines 130–156 define the
  four packed fill buffers and two error bits per buffer.
* In the same Ibex directory, `ibex_register_file_ff.sv` lines 45–60
  start at register 1. `ibex_id_stage.sv` lines 259 and 391–398 use an
  unpacked two-element array with element 1 at the low end of the netlist.

## Limits

The walk stops at FF outputs. It follows mux controls and selected lanes,
includes low carry inputs for sums, and conservatively includes all inputs
for reductions, comparisons and variable shifts. It follows the address
and enable of an asynchronous memory read. It does not infer a payload
connection through the stored word or test reset sequencing or polarity.

A structural candidate can be blocked by a condition. Yosys can also
simplify equivalent branches before this check, so an absent path alone
does not establish a false alarm in RTL. Pairs absent from both reports
are outside the comparison. This test cannot establish full-chip CDC
accuracy, data-hold safety or the absence of false negatives. See the
[small mux cases](../../cdc_structural/routes/mux/README.md) for
independently checked positive and negative labels.

## Fixed inventories for USB and SPI

[slots.py](slots.py) generates the expected pairs before reading any
reported edge. It uses the pinned Earlgrey checkout described above.
Run it on one CDC HTML report. Pass the flattened netlist to check the
entire inventory against the D, enable and asynchronous inputs.

```sh
python3 -B bench/opentitan/mux_projection/slots.py after/cdc_report.html \
  --net build/ff-audit/net.json --strict
```

* USB has twelve endpoints. In `hw/ip/usbdev/rtl/usbdev.sv` lines 481–486,
  endpoint i reads its own ready and pending bits. Exclude the twelve
  self-holds because the graph omits self edges. This leaves twelve
  same-slot ready-to-pending pairs and 264 absent pairs across slots.
* SPI has sixteen opcode slots. The mapping in
  `hw/ip/spi_device/rtl/spi_device.sv` lines 374–386 preserves slot
  numbers. The decoder in `spi_cmdparse.sv` lines 157–170 uses slots
  0 through 10, with 11 through 15 reserved for passthrough in
  `spi_device_pkg.sv` lines 154–175. Check every slot against each
  of three consumers, for 33 candidate pairs and 15 absent pairs.

Missing and duplicate endpoint bindings invalidate the score. A missing
edge counts as a miss for a positive label. An edge without a route
counts as present but fails the separate trace requirement in strict
mode. These are structural dependencies. Shared clock domains,
declarations and conditional logic can all affect a CDC verdict.
