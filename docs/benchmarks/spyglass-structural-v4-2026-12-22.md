# Structural CDC and connection evidence, 2026-12-22

Baseline `06bb60f`. The code, fixtures and audit update end at `5f32f46`.
The [earlier reference](spyglass-structural-v3-2026-12-22.md) and the new
adversarial probes have separate denominators. No rule weight, declaration,
waiver or expected golden count was changed to reduce the differences.

## Why connectivity changes CDC

A parent register named like a child's wire could replace the actual input
during name lookup. Changing only that unrelated register's clock could hide
a real crossing or add a fictitious one. A second register sampling the zero
in `{first,1'b0}` could also receive credit as a synchronizer stage. Both
cases now use the elaborated instance, signal declaration and selected bits.
The CDC graph and the connection report still use different extraction code.
A shared scalar launch/capture oracle tests both independently.

The two macro fixtures used a plain copy as a downstream consumer. A plain
copy adds a stage. The fixtures now compute parity to exercise the intended
one-stage and two-stage cases. The plain-copy variants remain separately
tested, including the three-stage requirement.

### Exhaustive binary controls

In 44 small, deterministic RTL designs, four one-bit launching FFs feed
separate one-bit receiving FFs through wiring or combinational operations.
A pair counts once per design. Verilator 5.032 toggled each of four inputs
from each of 16 starting words and captured the settled output after a
launch edge and a receive edge. The 2,816 transitions confirmed all 136
dependent and 520 independent pairs. This covers stable two-state inputs.

| Report | Exact designs before | Exact designs after | Missing pairs before / after | Additional pairs before / after |
|---|---:|---:|---:|---:|
| Connection JSON | 27/44 | 44/44 | 56 / 0 | 0 / 0 |
| CDC JSON | 32/44 | 44/44 | 0 / 0 | 138 / 0 |
| Console fanout trace | 13/44 | 17/44 | 14 / 0 | 352 / 352 |

A transformed dependency can be reported as approximate. It cannot certify
a required identity path. SGDC checks now distinguish an upstream dependency
from a second driver of the adjacent wire. Contested drivers still return
uncertain. The trace follows single-driver copies and widens other mappings
to whole ports. A future trace could carry proven input-to-output intervals
through each operation and label the remaining uncertain hops explicitly.

## SpyGlass comparison

The fixed replay with `--sgdc --extended-checks` retains 381/381 normalized
sites and grades across 104 designs with valid setup. SGDC alone matches
59/381. One invalid clock setup remains excluded. The 29 additional findings
across 21 designs are all accounted for below.

| Grade | Exposed structural risk | Conservative review | Intent unknown |
|---|---:|---:|---:|
| VIOLATION | 5 | 1 | 1 |
| CAUTION | 3 | 14 | 5 |

The review found no conclusive false positive in those 29 cases. Seven of
11 Port_input findings summarize receivers already reported individually
by Port_unsync. Three involve bus coherence. One concerns reset pins only,
and its rationale now calls for reset release checks. These 11 findings
are not 11 extra independent failures. Keep per-site IDs while grouping
the summaries by input for presentation.

A separate ARGO run used SpyGlass V-2023.12-SP2 structural CDC on 28 new
designs. Both tools read identical RTL and SGDC for each design. Compare
launch and capture FF pairs, retaining packed source subscripts in the
reference CSV. This is a site comparison, with synchronization status
scored separately. SpyGlass reported 63 pairs.

* Of 63 sites, 54 agree on the synchronized or unsynchronized disposition
  with no additional review. Seven more have the same chain plus a svlens
  fanout or bus caution. Two are recognized by SpyGlass across an isolated
  inversion. svlens requires a plain stage copy and reports a violation.
  A change there needs separate tests for enabled, mixed and tapped stages
  and an explicit policy on combinational delay between stages.
* The original run missed two reference sites and had 106 additional
  pairs. The new run misses zero and adds two. Both extra receivers depend
  on the sign bit of a widened signed input. Each changed on all 16 sign
  toggles. The unsigned control changed on zero. They remain reported.

The dedicated SpyGlass connectivity goal requires the unavailable
`soc_conn_adv` license. Connection evidence here uses RTL simulation,
literal SGDC path tests and the pinned lint results. Those results do not
measure equivalence to the dedicated goal.

## OpenTitan controls

On `ed044fc9`, `top_earlgrey` changes from 3,078 to **2,860 violations**
and from 524 to **521 with declarations**. Cautions remain at 1,614 and
1,477. No new violation or caution pair remains relative to the baseline.

The first hierarchy-only run introduced 558 violation pairs. A packed
function could reduce its entire input into an unused local but return
only selected fields. The ordinary reader treated every field as live.
The new proof requires disjoint, complete writes and no ambiguous
assignment or control flow. An independent RTL control explicitly wired
the response fields in the TL-UL generator and checker. That eliminated
the 558 additions and 215 earlier warnings. Projecting the command fields
removed the last three. The 2,860 pairs in this control and the new run
on original RTL agree in both directions. This establishes the effect
on the reported set. It does not prove every legal operating mode safe.

The [CDC audit](../../bench/opentitan/cdc_audit/README.md) replaces six
retired unknowns by five reviews and one unknown. The sample has eight
false positives, one reproduced transfer failure, 71 reviews and 20
unknowns. The observed false discovery fraction is 8/100. Known negatives
are unavailable for a design-wide false-positive rate. The depth-two
FIFO counterexample remains detectable. A temporary RTL correction removes
exactly 33 violations in both runs.

The [connection audit](../../bench/opentitan/conn_audit/README.md) covers
171,862 rows. All 8,464 open-output warnings have explicit open syntax in
the RTL. Whether leaving them open is intentional requires a separate
design review. Of 13,540 added approximate rows, 808 have targeted lane
assertions. Prioritize the remaining high-fanout pinmux selections for
mode-specific validation.

Local Release, ASan and coverage each passed 1,077 CTests including the
OpenTitan SPI check. Line coverage was 27,651/30,173 (91.64%). Seven clean
mutation controls stayed clean. The default gate caught 39/50 mutants,
and strict mode caught 50/50.
