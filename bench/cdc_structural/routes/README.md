# CDC register path cases

These original tests check the roles and bits that cross from `src_clk`
to an unrelated `dst_clk`. They check digital connectivity and the stated
structural policy. They do not establish physical metastability or timing.
Run `python3 tests/test_cdc_routes.py build-release/svlens -v` from the repository
root to check the CLI. The labels are fixed before the implementation changes.

The [packed mux cases](mux/README.md) check that a selected lane reaches
the receiver with the correct data and control inputs. They also check
for unrelated launch FFs left in the graph as informational crossings.

The [index mask examples](index_masks/README.md) distinguish attached
shift inputs, mapped mux paths and binary output changes for 32 designs.
The [bus permutation examples](bit_maps/README.md) check every retained
range and the intermediate signals on otherwise identical mappings.

The [blocking assignment cases](comb_order/README.md) sample a shared
temporary during a process and again after the last assignment.

The [indexed part-select reads](index_reads/README.md) compare each of
827 Q/D pairs in two register layouts with binary captures and mapped
mux inputs from both Yosys frontends. The same RTL can give different
structural paths at the two synthesis outputs.

The [masked register writes](index_writes/README.md) check all prior word
values against per-address capture tables. They distinguish mapped pins,
inputs that can change a capture, and feedback that retains old bits.

The [padded word writes](index_padding/README.md) check which columns an
index or enable can change after a default, partial or repeated assignment.

The [case selector fields](case_fields/README.md) compare the bits used by
synthesized comparisons with the inputs that can change the RTL output.
They include first-match priority, ascending ranges and Z wildcards.

The [indexed records](pages/README.md) check fields reached through multiple
dynamic indices, including gaps between banks and partial writes.

The [enabled second stages](enable/README.md) compare six ways to hold a
register with a local enable. Controls include an unregistered input,
a competing data value and an enable that reads the first stage itself.

## Fixed bypass pins

In [bypass.sv](bypass.sv), the two instances have opposite one-bit straps.
[bypass.csv](bypass.csv) identifies each launch, first destination and second
capture. Run `python3 check_bypass.py` here with Yosys on PATH. It independently
checks clock pins, second-stage inputs, D connections and selector inputs
after elaboration, flattening and constant folding.

Score each named launch/first pair once. The absent pairs check that dead inputs
are missing from the graph. The live roles have the following policy.

| Role | Expected behavior |
|---|---|
| copy | The first FF samples the launch FF directly. Its only reader is the second FF. No warning. |
| control | An asynchronous bit selects a value before capture. Copying the result does not synchronize the selector. Report Ac_cdc01. |
| logic | Combinational data feeds a two-stage chain. Flag the possible glitch with Ac_cdc02. |

## Repeated bits and first-stage taps

[wide.sv](wide.sv) repeats a source bit across a bus. The low bit comes
from either that source or a separate tag. A single second FF copies one
end, and a debug port can expose the opposite end. The intermediate rows
exercise composition through aliases. [wide.csv](wide.csv) lists the eight
configurations. Run `python3 check_wide.py` with Yosys on PATH. It checks
the D, Q, clock and debug pins before unused bits are optimized away.

The 48 labels cover two launch FFs at each of 4,033, 4,097 and 4,161 bits
for every configuration. Score each launch separately. Unused first-stage
copies do not count as additional synchronizers.

| Role | Expected behavior |
|---|---|
| absent | No first-stage D bit reads this launch. Expect no edge. |
| raw | The second FF copies a different launch. Report Ac_cdc01. |
| tap | The launch reaches both the second FF and an exposed first-stage Q. Report Ac_cdc05. |
| copy | The second FF reads this launch and no debug output taps it. No warning. |

The regression also checks a separate case where multiple first-stage
positions for one source bit reach second-stage FFs. Count distinct
first-stage positions for Ac_cdc03 even if the path view groups them.

## Incomplete bit evidence

[limits.sv](limits.sv) deliberately combines a self-reference, an oversized
bus projection and an unaffected FF. All four launch/capture pairs are raw
crossings. This is a coverage test. Feedback can prevent simulation from
settling, so the labels describe structural reads only.

For the optional long-chain test run `python3 check_depth.py /path/to/svlens`.
Every generated wire is an identity assignment. A source FF and 99,999
aliases use the full 100,000-signal budget. One extra alias interrupts bit
tracing. Both circuits must retain the same raw crossing.

## Complete third stages

[stages.csv](stages.csv) supplies the last D expression of
[stages.sv](stages.sv), both directly and through an alias. The
`lsb_first` string names the bit of `second_q` feeding each Q position
starting at bit 0. Run `python3 check_stages.py` with Yosys on PATH.
Only an unchanged full copy extends the whole chain under
`--sync-stages 3`. All 20 examples retain the separate multi-bit
coherency caution or a higher severity.

## Packed second-stage readers

[readers.csv](readers.csv) enumerates which bit of a first-stage register
reads the launched bit `s`, and which bit can be repeated onto upper lanes
of `q`. [readers.sv](readers.sv) is the first configuration. Run
`python3 check_readers.py` with Yosys on PATH. The checker independently
follows D and Q pins, including the choices on every second-stage mux.

The 12 lane pairs combine with five assignment forms, two filler values
and two ways to spell a repeated bit. Each of the 240 designs has a
single launch to score. These are correlated variants of one template.

| Role | D connections at the second register |
|---|---|
| mixed | The launched lane only feeds a mux with a competing input. No second stage. |
| tap | One D always copies the launched lane. At least one other D also uses the lane. |
| copy | Only one D reads the launched lane, unconditionally. Other lanes may be mixed. |

The regression also checks `stage_read` offsets in the JSON report.
In the network view, select the first FF, then follow its reader or
inspect the link to see which mux drives the next D input. Use
`--rtl-context` to include the corresponding source lines.

[fanout.sv](fanout.sv) separates two sources in a five-bit first stage.
Only lane 2, driven by `t`, feeds multiple second-stage positions. The
four copies of `s` instead use four independent chains. The oracle checks
reader counts of 1, 1, 2, 1 and 1. The regression also checks equivalent
whole-word and sliced assignments to the same receiving D pin.

## Projection under a route limit

Run `python3 check_project.py` with Yosys on PATH. The oracle works from
D and Q pins, with no dependency on an svlens report.

[project.sv](project.sv) exercises an 8,192-bit repeat and two operand
orders. [project.csv](project.csv) gives a set of sources for each D bit
from the least significant end. Digits identify the two word lanes and
`t` identifies the tag. OR is monotonic here, so every reachable data pin
can change the result with the other inputs low. A reduction can have
thousands of equivalent paths to a single D input.

[tag.csv](tag.csv) supplies eight placements and reads for [tag.sv](tag.sv).
Only the tag changes clock. Only a copy of the tag is a second stage of
that crossing. [distinct.sv](distinct.sv) raises the pressure to 4,097
distinct source FFs. The two controls read opposite ends of the first
register. The launch reaches offset 0. The structural path limit still
applies even when an independent next-state check identifies the lane.

`sampled_pairs()` in [check_project.py](check_project.py) places one, two
or three tag bits below, inside or above 8,192 repeated data bits. The
receivers read the same bus directly and through an alias. Yosys checks
all 245,826 D pins across the 15 designs. A full data map contains 4,096
two-bit copies. Explicit copies give one entry per tag bit. A replication
can describe every tag bit with one broadcast interval. The capture
still needs a limit notice when a sibling is sampled. Only FF pairs
missing mappings should show a partial path in these designs. Losing a
whole source in [distinct.sv](distinct.sv) leaves every pair uncertain.

## Small operands on a saturated bus

Run `python3 -B check_groups.py` with Yosys on PATH. Each of the 36
designs interleaves the bits of three launch registers of widths 3, 5
and 17 next to copies of a two-bit payload. They supply data, mux
selects or both. The group appears below, above or between the copies.
The four route counts per layout are 4,096, 4,097, 4,096 plus the size
of the group, and 8,193. Each copy takes one aligned route.

The oracle checks both launch and capture clocks, the launch data and
732,852 capture D pins, including mux input order and selects. The
direct and aliased captures give 288 unprotected FF pairs. Across the
216 pairs from small operands, all 2,400 source bit, capture bit and
role combinations should remain visible. Check every payload example
against its pins and mark any omitted mapping as partial. A capture
can carry a trace limit notice while some of its input maps are complete.

## Independent mux selectors

Run `python3 -B bench/cdc_structural/routes/check_selectors.py` with Yosys
on PATH. Eight sizes from 4,094 to 32,768 selectors each drive a parity
tree followed by a repeated capture, two different aliases or a capture
with two direct taps. Three more designs use 5,000, 8,193 and 17,500
selectors. Each combines a direct branch and a gated copy at an OR gate.
Check both RTL paths even when they share a pin mapping. These 27 control
designs have 639,909 structural combinations of source bit, destination
bit and role. The script checks clocks, D pins, both reconverging branches,
mux arms and selectors, then every reduction input before optimization.

Seven more designs exchange one mux arm with the selector. In mixed
designs, alternating bits of the same register drive DATA and control.
The tap, alias and fork cases must retain all 31,402 pin roles and their
individual RTL paths.

Four designs capture eight positions. A single parity result from 4,097
muxes feeds every bit in the first design (32,792 pin roles). The second
adds two branches and checks their order (32,800 roles). A mixed design
with 5,500 muxes leaves bits 2 and 5 tied low and skips the last alias on
bits 3 and 4 (33,018 roles). Check all three for complete coverage.

The fourth design alternates two aliases of the same net. Its 32,792 pin
roles share the first design's physical wiring. Their RTL steps differ
at every adjacent capture bit. This exceeds the current storage budget.
Check for a partial map and `origin_limit` at 4,096, and check the alias
in each surviving example against the RTL. Yosys checks the pins only.

Each full group of 64 selects skips bit 32. The tap layout also samples
that bit of the first register as data and uses bit 0 in both roles.
Check the recorded intermediate RTL steps for each selector separately.
A partial map may omit examples but cannot fill a hole or switch roles.
The parity output may cancel for some inputs. These are connectivity
labels and do not establish a timing violation.

## Dynamic reads of sampled buses

Run `python3 -B check_sampled_select.py` with Icarus and Yosys on PATH.
[The generator](check_sampled_select.py) produces 12 buses of 3,969,
4,097 or 4,225 bits. The checks visit every in-range index and all
binary launch inputs, 639,132 combinations in total. The wide receiver
copies the bus. A second receiver selects one bit with a runtime index.
A third uses that bit to control a mux.

* `scalar` and `reduced` repeat a single source bit or a reduction
  of the same three-bit interval. A nonpositional read maps every copy
  from a given FF to the same destination bit and role. One retained
  instance covers that mapping. Wide copies still need separate lanes.
* `mixed` and `sliced` vary the source bit. At 4,097 bits the sampled
  outputs for `src` omit bit 1 even though index 1 reads it. Keep the
  partial marker. At 4,225 bits later copies happen to include all
  three bits. Every control pin pair is now present on `guarded`.
  The data and wide copy maps still need a partial marker.

All six FF pairs per design are unprotected asynchronous reads. These
are structural mapping checks. Different operators can share endpoints
and still require distinct RTL examples.

The [control coverage set](control_cover/README.md) checks 16,391 pin
and role combinations across ten selectors, including 16,256 same-clock
connections. A complete control map must cover every Q/D combination
that sampling could have dropped. The receiver keeps its trace warning.
A complete map describes the structural pin relations represented by
the graph. It does not establish functional influence, enumerate every
intermediate RTL path or change any CDC rule.

## Per-pad output clocks

[pads.sv](pads.sv) is a smaller selector bank inspired by the output
muxes in OpenTitan `pinmux.sv` (Earlgrey revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`, lines 329–340). It uses 47
independent pads, 96 source bits and a retention input for each pad.
The widths and source assignments are test parameters. Run
`python3 check_pads.py` with Yosys on PATH. It checks the selector and
retention wiring and every selectable source's data and clock pins
against [pads.csv](pads.csv). Range endpoints in the CSV are inclusive.

Under `--extended-checks`, each of the 47 `multi` outputs requires one
`Port_output` review with all its possible drivers. The 47 `local_only`
outputs are single-clock controls. These labels assume free selectors
and describe structural coverage. They make no claim that an actual
configuration changes after reset or that a pad violates timing.

## Ordered updates and cycles

[Accumulator and ECC cases](accum.md) cover blocking reads of earlier
local values and six sensitizable cycles with live and masked paths. Run
`python3 -B check_accum.py` with Yosys to check the 38 destination bits
against the reduced designs. The original OpenTitan comparison is optional.

## Active roles at the route limit

[roles.sv](roles.sv) surrounds two candidate reads of the tag with
constant-masked reads of that same FF. The two middle bits can use the
tag as data, a mux select, both or neither, as listed in [roles.csv](roles.csv).
For each side width W in 3,968, 4,096, 8,192 and 8,320, Yosys checks the
entire receiver input. Bit W+1 takes the tag as data and bit W+2 as
select when present. Each unused bit is zero. A partial route can still
show these exact offsets.

`check_project.py` also generates two guarded writes from [distinct.sv](distinct.sv).
One arm drives zero, the other receives all 4,097 distinct sources through
an alias. Reversing the arms must preserve the asynchronous tag crossing.
When a whole source may be missing, seeing a masked use alone cannot
justify removing that source.

## Repeatable path evidence

The three independent FFs in [declarations.sv](declarations.sv) can appear
in any of six orders. `check_project.py` verifies all 8,193 input pins
in each order. The chosen lane examples and the FF edge flags should
be identical despite the route limit. For two reports from unchanged
RTL, the [repeatability checker](../repeat/README.md) also compares the
ordered intermediate steps, including their RTL locations.

## Sign extension

Run `python3 -B bench/cdc_structural/routes/check_sign.py` with Yosys on
PATH. Eight designs use both declaration directions for a three-bit FF.
They widen a signed or unsigned value, including explicit signedness
changes. Of 24 candidate pairs, 16 reach a receiver and eight end in
constant padding. The sign bit alone feeds the high selections. A single
selected copy is aligned and a three-bit selection is a broadcast. The
low bit always feeds a separate receiver. The script checks D and clock
pins before optimization independently of the svlens graph.

## Addressed writes

The [two-word storage set](storage/README.md) checks 768 possible pin
pairs across 16 layouts and expressions. The independent capture and
synthesis checks include the previous storage value. Constant padding
has no data source, but the address and enable can still change it.
