# Structural CDC and bit dependencies, 2026-12-22

This local review compares `b207a8b` with the implementation through
`1b008bc`. The [previous review](spyglass-structural-v5-2026-12-22.md)
describes the original reference set. The SpyGlass results are normalized
records captured earlier on ARGO. The dedicated connectivity goal still
needs a `soc_conn_adv` license.

## Evidence by question

| Question | Fixture population | Result |
| --- | --- | --- |
| Which launch and capture bits can be related? | 25 combinational modules | 112 required pairs. End-to-end JSON omissions fell from 13 to 0. |
| Do those paths reach a receiver on a different clock? | The same logic with a receiving FF and two clock domains | Both CDC modes retained 112 violations and eliminated 13 extra pairs. |
| Can a trace follow stored data without shorting D to Q? | The 25 modules and two sequential controls | Fan-in and fan-out each retained all 119 pairs. Additional candidates fell from 68 to 0 per direction. No combinational FF bypass. |
| Did the earlier paths survive? | 44 separate designs | Connection JSON, CDC and both trace directions agree with all 656 binary pairs. |

The 13 JSON omissions were selector bits (2), arithmetic (5), tri-state
enables (4) and a scalar function call (2). The 13 additional CDC pairs
were different. They came from a conditional port (4), addition (1)
and a tri-state bus (8). Verilator 5.032 enumerated all binary input
values of the five affected modules. Comparing vectors that differ in
one bit confirmed 39 dependencies across those five modules.

The arithmetic sweep covers 648 variants of addition and subtraction
with named, cast and unsigned operands, widths 1 to 3 and result widths
1 to 4. Of 6,480 possible pairs, 4,748 were dependent and 1,732 were
independent. Default and extended CDC, JSON and both trace directions
agreed with all pairs. Verilator checked 41,472 settled observations,
including repeated stimuli for narrow inputs. These are correlated
variants of two operations. The checks do not test X/Z propagation,
timing, glitches or metastability.

## What is proven

The shared carry bound prunes high input bits that cannot affect a
lower result. Zero extension can also bound the highest possible carry.
Subtraction retains high borrow bits. The connection mapper limits a
single operation to 64 bits and budgets expansion per assignment.
Scalar function projection requires a single bitwise return using both
input formals. Trace-only FF mapping requires a single unguarded edge
and a complete map of the fixed data lanes. Extra processes, reset,
conditional capture and hierarchical overrides retain broader traces.

SGDC can resolve scalar pins on a packed local wire used exclusively
for fixed pin connections. Swapping lanes reverses required and forbidden
results. Control paths, arithmetic, unresolved drivers and sequential
influence cannot certify a wire copy. For the original 13 missing JSON
pairs and 68 extra trace candidates, both SGDC commands still return
`uncertain path` (162 queries, exit 255). A missing candidate in a trace
is insufficient evidence to discharge an SGDC constraint.

## Reference replay

* The 104 designs with valid setup match 381/381 reference sites and
  grades with the same SGDC and extended checks. Seven extra violations
  and 22 extra cautions remain. A second group of 28 designs matches 56
  of 63 dispositions, with seven recognized chains receiving an extra
  caution and two additional simulated sign-extension destinations.
* E2 has seven clean controls and 50 seeded variants. All controls
  passed. The default gate flagged 39 variants and strict flagged 50.
  The development set is unsuitable for estimating unseen-bug recall.
* Release, ASan and coverage each passed 1,079 CTest cases, including
  OpenTitan SPI. Instrumented line coverage was 28,340/30,886 (91.76%).
  The ASan run preceded a whitespace-only tuple layout change.

## OpenTitan

On `ed044fc9760b`, Earlgrey moved from 2,860 to 2,854 violations with
1,614 cautions. Example declarations leave 521 violations and 1,477
cautions. AES, HMAC and UART retained their prior CDC tuples.

The six removed paths connected two OTP launches to three receivers
on the recovery alert. In `hw/ip/entropy_src/rtl/entropy_src.sv` lines
156–157, exchanging recovery and fatal alert outputs moved all six
remaining OTP paths to the other channel. The other 171,616 normalized
rows stayed fixed. The old binary reported both channels for either
wiring. This is a focused check of the lane assignment.

The [connection audit](../../bench/opentitan/conn_audit/README.md)
covers 808 specified bit pairs and all 8,464 open-output warnings. All
46 required and nine forbidden Earlgrey path checks pass. Five reference
pairs now require an additional unranged control influence alongside the
original data range. The 189,904 report rows contain 6,372 additional
approximate endpoint combinations relative to the preceding report.
Six of the 20 stratified labels changed. One new source is tied low by
the selected configuration. Wiring evidence alone cannot establish
functional activation, design intent or a population false-positive rate.

## Reproduction

Run the following commands from a configured checkout with the pinned
OpenTitan sources available.

```sh
cmake --build build --target svlens
python3 -B tests/test_conn_lane_dependencies.py build/svlens
python3 -B tests/test_conn_ff_trace.py build/svlens
python3 -B tests/test_conn_sgdc.py build/svlens
python3 -B tests/test_cdc_reconvergence.py build/svlens
python3 -B -m unittest discover -s bench/opentitan -p 'test_*.py'
```
