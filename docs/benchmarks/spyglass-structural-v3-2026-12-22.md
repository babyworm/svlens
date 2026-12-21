# Structural checks and OpenTitan re-review, 2026-12-22

This follow-up compares `d1f7364` with `6a323d4`. The [previous site
comparison](spyglass-structural-2026-12-22.md) used SpyGlass V-2023.12-SP2.
We kept the RTL, SGDC, exclusions and scoring keys for that comparison.
The additional cases below are development tests. They measure specific
behaviors and do not estimate general accuracy.

## What changed on the real design

The [OpenTitan audit](../../bench/opentitan/cdc_audit/README.md) uses
`ed044fc9760bdf9fc075d0015ba1db07fa075355`, the synthesis filelist and no
SDC. The default target configuration matters for pin selection. A literal
child input can select the registered arm of a mux. The checker now
excludes the inactive arm when no other driver or opaque terminal
contests the select. Other live uses still count.

| top_earlgrey | VIOLATION before | VIOLATION after | CAUTION before | CAUTION after |
|---|---:|---:|---:|---:|
| Default | 3,108 | 3,078 | 1,615 | 1,614 |
| Same ten example declarations | 540 | 524 | 1,477 | 1,477 |

All 27 removed wake-state paths still reach the activity filter. The
other removals are three USB link-state crossings and one combinational
caution. AES, UART and HMAC retain their original CDC rows. Connectivity
retains the same 158,323 connections, zero errors and 8,464 warnings.
The three optional read checks still bring the count to 9,249.

Two prior FP labels required correction. The SPI chip select affects
SD0 output enable, so the wake filter capture needs review. A FIFO
return pointer reaches the timer enable through the depth-two decoder.
The [paired FIFO test](../../bench/opentitan/cdc_audit/test_fifo_pointer.py)
reproduced a stalled transfer and isolated 33 structural findings across
11 instances. Changing one operand in a temporary design removes exactly
those 33 violations, both before and after declarations. The comparison
table uses the original RTL.

One sampled false alarm disappeared with the filter change. The next
ranked endpoint, Ibex fetch enable to power-manager reset cause, needs a
sequencing review. Of the new 100 rows, 8 have FP labels, 1 has a confirmed
dependency and a functional counterexample, 66 need review and 25 remain
unresolved. We retained 97 original judgments. This is a sample of reports.
It has no denominator of known negative paths.

## Commercial reference and controls

* With `--sgdc --extended-checks`, all 381 reference sites have the same
  grade on the 104 designs with valid setup. One clock-mux setup remains
  excluded. The 7 additional violations and 22 additional cautions still
  require review. With SGDC alone the results are 59 exact, 12 different
  grades, 310 missing and 9 additional sites.
* Whole-register protection remains 141/143 across 105 designs. The two
  disagreements mix protected and unprotected lanes. They remain blocking.
  A separate comparison includes those two and 15 new cases run through
  `cdc_setup_check` and `cdc_verify_struct` on ARGO. Bit evidence increases
  from 23/84 to 84/84. A fixed XOR inversion counts as a structural chain
  in this comparison and is identified as inverted in the JSON. The test
  also checks the qualifier or second-stage witness. No bit result earns
  extra credit in the whole-register comparison.
* Six additional `lint/lint_rtl` cases cover registered and conditional
  drivers, wrapper outputs, defaults, range selections and a single-use
  wire. Matching W415 overlap intervals increase from 0/9 to 9/9 with
  zero extra intervals. The earlier 28-port grade comparison stays at
  16 by default, 26 with `--strict-width` and 28 with that flag plus
  `--warn-partial-inputs`.
* On the supplied 57 E2 designs without SGDC, both revisions block 39/50
  mutants by default and 50/50 with `--strict`. All seven clean controls
  have zero violations and cautions. A nonzero exit here measures a
  finding anywhere in the mutated design.

## SGDC path scope

The [Synopsys connectivity overview](https://www.synopsys.com/content/dam/synopsys/verification/white-papers/vc-spyglass-connectivity-linting-wp.pdf#page=4)
describes required and illegal paths. The installed connectivity guide
identifies Soc_02 and Soc_09. SpyGlass parsed the four literal path
constraints in the lint run. Its connectivity goal stopped before checking
them because the `soc_conn_adv` license was unavailable. These rules have
**no commercial result** in this comparison.

The [CLI examples](../cli-help.md#sgdc-connectivity-paths) cover the
supported whole-port syntax. Local controls check 144 required or illegal
paths with straight and crossed wiring, widths 1, 4 and 8 and zero, one
or three intermediate modules. Separately, 42 masked transfers and 254
shared-qualifier variants check all nonempty proper subsets at their
respective widths. The [paired suites](../../tests/cdc/README.md#paired-detection-and-false-positive-checks)
also check invalid and ambiguous inputs, repairs, aliases, alternate drivers
and destination-only changes. Phase, metastability, arbitrary Tcl and
general protocol correctness remain outside these checks.
