# Structural CDC and connectivity comparison, 2026-12-22

See the [follow-up measurements](spyglass-structural-v3-2026-12-22.md) for literal
connectivity paths, per-bit results and the corrected OpenTitan audit.

The extended SGDC checks match all 381 reference sites and grades on
104 designs with valid setup. svlens also reports 29 sites. Five new
matches come from naming existing receivers. The comparison measures
agreement on these examples. It cannot estimate the false-positive rate
in a production design.

## Method

The reference used SpyGlass V-2023.12-SP2 on ARGO, with
`cdc/cdc_setup_check`, `cdc/cdc_verify_struct` and `lint/lint_rtl`.
Both CDC passes used the same authored RTL and SGDC. The comparison
replays normalized reference data. New driver, input and reset examples were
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
| E2 | 56 | 281/281 | 281/281 | 7 |
| Independent | 16 | 48/48 | 48/48 | 2 |
| Hierarchy | 16 | 32/37 | 37/37 | 5 |
| Direct ports | 16 | 15/15 | 15/15 | 15 |

The table compares `ded001c` with `a12a1f2`. Exact matches moved from
373 at `2d6581e` to 376 and then 381. Additional sites went from 35 to
34 and then 29 (7 VIOLATION and 22 CAUTION). No grade differs on a
matched site. With SGDC alone, the result remains 59/381 exact, 12
grade differences, 310 misses and 9 additional sites. Enable
`--extended-checks` to reproduce the table.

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

## Sixteen additional RTL iterations

The first seven changes in this round added receiver aliases, split reset
groups, single-clock input pairs and opt-in connectivity checks. The
following iterations tested those changes. Each row used new RTL or a
mutation. Two rows preserved already correct behavior. The other fourteen
started with a failing test. The same controls run without a commercial
tool. The additional cases are separate from the 381-site denominator.

| # | RTL contrast and expected result | Local commit |
|---:|---|---|
| 1 | 4,096 versus 4,097 bits, both concatenation orders. An untracked wire supplies no positive drive evidence. | `3598d18` |
| 2 | Known constant padding can support WARN. X, Z and a driven slice outside the binding cannot. | `5a8e8bf` |
| 3 | A full static permutation preserves reset pair evidence. Duplicated or dynamic lanes do not qualify. | `5c66a0a` |
| 4 | Control only. Opposite clock edges and reset polarity exclude an independent pair. Equivalent inversion aliases still qualify. | `43119cf` |
| 5 | Exposing or branching the first scalar stage disqualifies a supplemental reset pair. A second-stage tap is allowed. | `699ffe1` |
| 6 | An unresolved wildcard may consume a visible input. Explicit opens and shadowed names remain distinguishable. | `bdb805d` |
| 7 | Control only. Remove an assignment index or a partial alias to recover exactly the newly unused port. | `b171f5f` |
| 8 | An active default assertion disable condition reads its reset. An inactive generate branch has no effect. | `309598d` |
| 9 | A second writer on the selected lane blocks an alias. A writer on another lane leaves it intact. | `b041988` |
| 10 | Fixed one-bit part selects and bit selects agree on ascending ranges. A runtime selector gives no alias. | `991ec9a` |
| 11 | A fixed child input owns its own gaps. A separate local read on the same wire can still fail. | `cc995fd` |
| 12 | A dead branch or a write later overwritten with Z cannot establish drive evidence. A complete reset pair can. | `4cc9107` |
| 13 | An invalid select or zero divisor cannot justify a warning grade. Check valid selections and arithmetic too. | `6fd4771` |
| 14 | Keep independent local gaps when another slice feeds a cast, expression or child output. Preserve opaque exclusions. | `2690c86` |
| 15 | Check a floating operand beside replicated constants and parameters, including unknown and zero repetitions. | `3a5288a` |
| 16 | Check an entire replicated binding, each destination interval, deduplicated origins and an all-driven repair. | `a12a1f2` |

## Interpreting the additional sites

* **Output names.** Three Reset_sync02 and two Clock_sync05a sites use
  `far_o` or `local_o` in the two `leaf_duet` designs. The report now
  appends proven output names to existing receiver paths. The unchanged
  scorer finds those five names. The FF identity, grade and waiver target
  stay unchanged. Dynamic selections and overlapping writes are excluded.
* **Additional violations.** All seven are `Port_unsync`. The examples
  have a single sampled stage (`shared_pad_probe`), logic before sampling
  (`logic_alias`), an enabled capture (`conditional`), a visible first
  stage (`early_tap`, `leaf_tap`), XOR before the second vector register
  (`bus_logic`) or a dropped and repeated lane (`bus_drop`). External
  stability, enable timing and downstream use still require review.
* **Additional cautions.** Eleven concern input fanout, five are
  Ac_cdc11 annotations, two concern resets used as data, two concern
  reset release or independent receivers, one concerns a bus and one
  concerns sampling on both edges. They can overlap another finding.
* **Reset grouping.** On 36 separate RTL variants, 16 matched the
  normalized reset, receiving clock and receiver groups exactly. In 20,
  svlens included every reference group and reported further independent
  receivers. The earlier counts were 11 exact, 10 with extras and 15
  missing at least one group. The comparison collapses bit indices.
  A waiver for one vector no longer covers a different receiver.
* **Protection.** The frozen whole-FF comparison across all 105 designs
  still matches 141/143 pairs. Two have mixed protection. On direct inputs
  the chain comparison gives 12/14 scalar and 32/34 vector lanes, up from
  28/34 vector lanes. `Port_logic_chain` and partial `lane_evidence` remain
  supplemental. All 256 mappings of four lanes yielded 24 complete
  permutations and 232 unsafe branches.
## Connectivity and warning review

* On 28 previously reviewed ports the grade matches 16 by default,
  26 with `--strict-width`, and 28 with both `--strict-width` and
  `--warn-partial-inputs`. All three policies locate all 28 ports.
  The latter option only affects proven direct gaps. An X or Z alone
  gives insufficient evidence.
* A separate clocked design matches 12/12 W110 widths. Two W415 designs
  match eight overlap intervals on seven wires. The W528 check finds
  28/28 selected output bindings and zero of 28 read controls.
* The local W123 example identifies four undriven wire ranges. On a
  split wire, a child input and a local read of the same floating slice
  share one diagnostic. A disjoint local slice has its own finding.
  In the W240 controls, svlens reports 4, 0 and 5 inputs. The reference
  reports 4, 0 and 3, using a representative for repeated instances.
* The padding and replication probes expose a remaining difference.
  In `input_pads.sv`, svlens retains ERROR on `c`, `e`, `f` and `g`
  where only unknown or high-impedance padding accompanies a gap.
  The reference reports W287a warnings there. It also omits `b` in
  that fixture and `f` in `input_repeat.sv`. svlens keeps their visible
  missing lanes. Neither probe counts toward the 28-port result.
* The original comparison used 158,323 OpenTitan connections, including
  ten paths restored beside constant padding at `u_rom.u_prince.data_i`.
  The [current connection audit](../../bench/opentitan/conn_audit/README.md)
  has 171,862 rows after tracking repeated and inverted bits through ports. None of
  the added rows entered the original 20-row sample. Default findings
  remain at zero errors and 8,464 warnings.
  The three optional read checks add zero local wire errors, 30 unused
  outputs and 755 unused inputs. Of the outputs, 17 feed only an assertion
  removed by `SYNTHESIS` and 13 have `unused_*` names.
* The 755 input warnings cover 19 source declarations. The elaborated
  parameters confirm 306 pass-through FIFOs with `Depth=0` (612 clock
  and reset pins) and one KMAC with `EnMasking=0` (two EDN pins). A
  source check found 134 more clock or reset pins and seven other
  inputs mentioned only at declaration in their module file. The latter
  are `dmactive_i`, two `sram_error` pins and two pairs of `wipe_secret`
  and `wipe_v`. These are review candidates. Design intent is unconfirmed.
  No name-based suppression is applied.

Remaining work includes per-bit readers, conditional output drivers and
opaque aliases. The [SGDC subset](../cli-help.md#sgdc-clock-declarations)
has limited syntax. FIFO protocol, full functional connectivity and
timing closure require separate verification.

## Running the checks

```sh
ctest --test-dir build -R '^(cdc_pair_|conn_((port|width|driver)_pairs|origins|partial_inputs|unread|unread_inputs)$)' --output-on-failure
svlens cdc --top top --sgdc clocks.sgdc --extended-checks --format json -o cdc-out design.sv
svlens all --top top --cdc-sgdc clocks.sgdc --cdc-extended-checks --conn-strict-width --conn-warn-partial-inputs --conn-format json --cdc-format json -o all-out design.sv
```

Active findings can produce a nonzero exit. Inspect the reports and
check for execution errors separately.
