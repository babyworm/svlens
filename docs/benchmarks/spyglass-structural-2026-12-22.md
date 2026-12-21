# Structural CDC and connectivity comparison, 2026-12-22

The extended SGDC checks match 376 of 381 reference sites and grades.
Five output names still differ. svlens reports 34 additional sites.
These numbers measure agreement on the reviewed designs. They cannot
estimate the false-positive rate in a production design.

## Method

The reference used SpyGlass V-2023.12-SP2 on ARGO, with
`cdc/cdc_setup_check`, `cdc/cdc_verify_struct` and `lint/lint_rtl`.
Both CDC passes used the same authored RTL and SGDC. The comparison
replays normalized reference data. New driver and reset examples were
also run on ARGO. The connectivity comparison covers selected lint checks.
In svlens, `conn` reads RTL and the CDC stage of `all` consumes SGDC.

We kept the existing site keys, grade mapping and controls. Each key
includes a case, family and hierarchical site, with the original direction
or receiver set. A reference Error requires VIOLATION and a Warning
requires CAUTION. INFO earns no credit. One of 105 designs,
`two_ff__clock_mux_dst`, had a setup error and is excluded below.
The corpus was used during development.

| Extended SGDC | Designs | Exact before | Exact after | Additional after |
|---|---:|---:|---:|---:|
| E2 | 56 | 279/281 | 281/281 | 7 |
| Independent | 16 | 48/48 | 48/48 | 2 |
| Hierarchy | 16 | 32/37 | 32/37 | 10 |
| Direct ports | 16 | 14/15 | 15/15 | 15 |

The baseline is `2d6581e`. Totals moved from 373 to 376 exact matches
and from 35 to 34 additional sites (10 VIOLATION, 24 CAUTION after).
With SGDC alone, both versions match 59/381 exactly, differ in grade
at 12 sites, miss 310 and add 9. Use `--extended-checks` for this review.

## Gaps addressed with paired RTL tests

Each behavior change started with a failing case, then the matching
implementation and controls. The [test index](../../tests/cdc/README.md#paired-detection-and-false-positive-checks)
links the executable cases.

| Reference or gap | New behavior and guard | Local commits |
|---|---|---|
| W415 | Detect overlapping wire drivers and registered child outputs. Keep disjoint slices, floating inputs and forwarded Z out. Respect excluded ports. | `fceecca`, `81d3374`, `88e94f1`, `b5238ec` |
| W528 and W123 | Opt in to unread output bindings. Track upstream wire offsets for sole exact copies of missing input bits. An assertion consumes a signal only when elaborated. | `fa7af53`, `841d0e3`, `03b37d9` |
| Reset_sync04 | Include independent input chains, full local bus copies and fixed XOR lane inversions. An inversion gives no data synchronizer credit. | `ae52da6`, `bd61ede`, `9393157` |
| Ac_conv04 and shared inputs | Name the coherent receiver needing skew review. Recognize a one-to-one static permutation. Expose missing and duplicated lanes without clearing the violation. | `77a0b1a`, `2599f3e`, `9eb4368` |
| Mixed data protection | Show an enable or a second copy on upper lanes while retaining bit zero as unsafe. | `16b316c`, `2f63f11` |
| Endpoint evidence | Resolve unique, transparent output aliases. Show two registers after scalar input logic as INFO while preserving hazard checks. | `dd15c0e`, `0abe92c` |

## Remaining differences

* **Output names.** Three Reset_sync02 and two Clock_sync05a sites use
  `far_o` or `local_o` in the two `leaf_duet` designs. The internal FFs
  from `driver_aliases` occur in the corresponding paths at the expected
  grade and, for reset, clock. The paths contain additional receivers.
  They remain outside the exact score.
* **Reset grouping.** In 17 further RTL variants, the normalized reset,
  receiving clock and receiver groups matched in 8, including 3 with no
  findings. In 8 more, svlens also flagged `rs1`. One grouped `rs1`
  with `wgray`. A shared reset does not prove simultaneous release.
  Review the additional chain before considering any suppression.
* **Protection.** The frozen whole-FF comparison across all 105 designs
  still matches 141/143 pairs. Two have mixed protection. On direct inputs
  the chain comparison gives 12/14 scalar and 32/34 vector lanes, up from
  28/34 vector lanes. `Port_logic_chain` and partial `lane_evidence` remain
  supplemental. All 256 mappings of four lanes yielded 24 complete
  permutations and 232 unsafe branches.
* **Connectivity.** All 28 previously reviewed ports were located.
  Grade agreement was 16/28 by default and 26/28 with `--strict-width`.
  Both remaining strict differences concern partially undriven inputs
  graded ERROR locally and Warning in the reference. A separate clocked
  design matched 12/12 W110 port widths under both policies. The two W415
  designs matched eight overlap ranges on seven wires. The opt-in check
  found 28/28 selected W528 bindings and no hits on 28 read controls.
  The W123 origin fields add context to an existing finding. They do
  not enumerate all floating internal nets.
* **OpenTitan.** The synthesis filelist for `top_earlgrey` yielded 158,313
  connections, zero errors and 8,464 warnings. `--check-unread` added 30
  warnings. In 17 instances, `rspfifo_wready` feeds only an assertion
  removed by `SYNTHESIS`. The other 13 use `unused_*` names. Intent is
  unconfirmed. None were suppressed by name.

Next work includes reset grouping across independent vector chains,
per-bit readers, conditional output drivers and opaque aliases. The
[SGDC subset](../cli-help.md#sgdc-clock-declarations) has limited syntax.
FIFO protocol, full functional connectivity and timing closure require
separate verification.

## Running the checks

```sh
ctest --test-dir build -R '^(cdc_pair_|conn_((port|width|driver)_pairs|origins|unread)$)' --output-on-failure
svlens cdc --top top --sgdc clocks.sgdc --extended-checks --format json -o cdc-out design.sv
svlens all --top top --cdc-sgdc clocks.sgdc --cdc-extended-checks --conn-check-unread --conn-format json --cdc-format json -o all-out design.sv
```

Active findings can produce a nonzero exit. Inspect the reports and
check for execution errors separately.
