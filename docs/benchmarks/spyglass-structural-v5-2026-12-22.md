# Bit tracing and structural CDC follow-up, 2026-12-22

The baseline is [the fourth review](spyglass-structural-v4-2026-12-22.md)
at `2326f95`. Implementation and RTL checks run through `c196a53`.
All comparisons reuse the same RTL, clocks and declarations on both sides.
The SpyGlass evidence is a replay of normalized results from ARGO.
The dedicated SpyGlass connectivity goal still needs a `soc_conn_adv`
license. The connection checks below use RTL and explicit path oracles.

## Bidirectional tracing

The four launch FFs in each of 44 RTL designs were toggled one input
at a time for all 16 initial values. Verilator 5.032 observed 136
dependent and 520 independent launch/receive pairs across 2,816 settled
transitions. Each direction is scored against the same 656 pairs.
A pair counts once even if several paths connect it.

| Report | Exact designs before | Exact designs after | Missing before / after | Extra before / after |
|---|---:|---:|---:|---:|
| Connection JSON | 44/44 | 44/44 | 0 / 0 | 0 / 0 |
| CDC JSON | 44/44 | 44/44 | 0 / 0 | 0 / 0 |
| Fan-out trace | 17/44 | 44/44 | 0 / 0 | 352 / 0 |
| Fan-in trace | 17/44 | 44/44 | 0 / 0 | 352 / 0 |

The command now carries proven bit positions through permutations,
repetitions, masks, shifts, padding, fixed module pins and local aliases.
The trace only narrows a mapping when all writes are accounted for.
A control can influence disjoint bits while remaining a non-positional
dependency. The full rules and work limits are in the
[CLI guide](../cli-help.md#--trace).

The additional controls use a separate denominator.

* All 18 exact combinational probes matched in both directions. All nine
  remaining probes retained the required paths. Five of seven conditional
  or opaque cases and both clocked cases kept extra candidates. The
  connection JSON has incomplete end-to-end edges on four of the seven
  cases involving runtime selection, arithmetic, tri-state logic and a
  function call. The two register barriers have no D-to-Q bypass.
* The 28 assignment patterns and one nested struct matched in the
  connection JSON and both directions. Index order matters. For
  `logic [3:0] o`, the pattern `'{0:i[3],1:i[2],2:i[1],3:i[0]}` routes
  input 0 to output 3. Descending indexed dimensions require reversing
  the order that the elaborator supplies. Struct fields retain their order.
* In `if (i[0]) disable blk; o=~i;` the block can retain previous data.
  The connection JSON includes all seven dependencies. Both trace
  directions retain those seven plus nine candidates. Only a resolved
  scalar guard that exits the same named block and precedes a supported
  assignment gets explicit control edges. Nested exits can remain coarse.
* The port tests checked 256 pairs of two-bit four-state constants, 48
  width and signedness cases and 48 uncertain SGDC path queries. A
  positional or control dependency cannot certify an identity copy.

## Structural CDC

The 104 designs with valid setup still match **381/381** normalized
reference sites and grades with `--sgdc --extended-checks`. The 29
additional sites remain visible. Of the 11 `Port_input` cautions, seven
share a receiver with an open `Port_unsync` violation. The strict console
and Markdown group those records. Three bus reviews and one reset review
stay separate. Across four CLI modes on all 11 designs, the individual
IDs, non-Markdown artifacts and exit codes remained unchanged.

In the separate set of 28 designs, both formerly disputed inverter sites
now agree on synchronization. Of the 63 reference pairs, 56 have matching
dispositions and seven have a recognized chain plus an additional caution.
No reference pair was missed. The two extra sign-extension receivers
remain because toggling the sign bit changed both simulated outputs.

An isolated scalar inversion between the first two receiving FFs can
qualify for a structural chain. Both captures must be unconditional and
the first stage must be isolated. A second inverter, enable, reset, extra
load, ambiguous driver or explicit delay blocks the exception. This
includes taps of an intermediate alias through a hierarchical reference.
A hierarchical write invalidates the affected proof. General hierarchical
write propagation remains incomplete. The inverter does not establish
equality for an SVA assertion. Check polarity and resolution time in the
physical implementation.

## OpenTitan

At `ed044fc9760b` all CDC source, destination, rule, grade and synchronizer
tuples remained unchanged in Earlgrey, AES, UART and HMAC. Earlgrey had
2,860 violations and 1,614 cautions before declarations, 521 and 1,477
afterwards. The 14 added conditional connections in two flash banks are
all approximate. All 171,862 previous rows and the 20 labeled rows are
unchanged. The [audit](../../bench/opentitan/conn_audit/README.md)
records the evidence and the limits of that sample. An open output
alone does not establish a design defect.

All seven clean mutation controls passed. The default gate caught 39/50
mutants and the strict gate caught 50/50. These fixtures cannot establish
a false-positive rate on production designs.
