# Extended structural CDC and RDC checks

Use `--extended-checks` to review data and control dependencies, reset release,
clock gates, and analysis coverage. In `svlens all`, use `--cdc-extended-checks`.
The option is off by default. Run both modes with the same elaboration and
constraints before changing a CI baseline.

```sh
svlens cdc -F rtl/filelist.f --top soc_top --format json -o before
svlens cdc -F rtl/filelist.f --top soc_top --format json -o after --extended-checks
jq '.structural.rdc_matrix | sort_by(-.edges)[:10]' after/cdc_report.json
jq '.crossings[] | select(.rule == "Rdc_crossing") | {source,dest,path,rationale}' after/cdc_report.json
```

`CAUTION` contributes to the exit code with `--strict`. `INFO` never does.
Existing waivers apply to the reported endpoints. A broad endpoint waiver can
also match a new finding. Check `waiver.original_category` and `rule` when
comparing runs. The [JSON inventory](schema/cdc_report.md#structural)
counts paths before waivers and gated-data filtering.

## Output names on receiver paths

For `Port_input` and external `Reset_release` findings, a unique transparent
output alias may follow the receiver names in JSON `path`. When present,
`receiver_count` gives the number of leading receivers. The suffix helps
match reports that name an output instead of its internal FF. The original
FF remains the waiver target. A fixed one-bit selection can carry an alias.
Dynamic selections and overlapping writers give no such evidence.

## Interpreting the findings

| svlens rule | What to check |
|---|---|
| `Rdc_crossing` | A source FF can change asynchronously while a same-clock receiver has a different effective reset or no active asynchronous reset. Review reset ordering and isolation. Repeated memory columns give the first destination range, bit stride and word count. An aligned range pairs equal offsets in each word. `path` lists the source reset, both FFs and the destination reset when present. |
| `Reset_release` | Review the destination clock, assertion polarity, release value and consecutive copies. A short chain or use of an intermediate tap needs review. Unknown external release and recognized complete chains are informational. Existing foreign-driver findings keep `Ac_cdc06` (a VIOLATION; recognized async-assert / sync-deassert chain stages are exempt). |
| `Reset_duplicate` | Independent chains release the same reset into one clock domain. Each independent vector pair has its own finding and waiver target. A full input bus can qualify on a single receiving clock. Review fixed lane permutations and first-stage fanout. A shared final stage is a single chain. |
| `Reset_logic` | A reset cone combines inputs or uses a runtime selector. Look for diverging paths that meet again. The representative pin and fanout count identify the affected group. |
| `Reset_data`, `Reset_style`, `Reset_polarity` | A reset also feeds data or control, selects a synchronous constant load, or has conflicting effective polarities. A normal outer asynchronous guard and release-stage copies are excluded. |
| `Reset_constant`, `Clock_constant`, `Clock_data_constant` | Check whether a tied-off reset, clock or single unconditional D input is intentional in this elaboration. The D-input hint is informational. A value that calls a user function is not evaluated, so it gives none of these. |
| `Clock_enable` | A gate control comes from another clock with insufficient synchronization, or its origin is unresolved. `--ignore-gated` only hides low-severity gated data crossings. |
| `Ac_cdc05` | Review combinational clocks, latch phase, shared mux inputs and upstream clock logic. A separate use of this ID covers early synchronizer fanout (a VIOLATION in both modes, or a CAUTION where svlens cannot tell). Both can occur on the same FF. |
| `Clock_edges`, `Clock_driver`, `Clock_divider` | Review both-edge use, selected bus bits, FF-driven clocks and cascaded dividers. |
| `Port_input`, `Port_output` | One top-level bit range reaches first captures in multiple domains, or combines last drivers from multiple domains. `path` lists the participating FFs. One representative FF appears in the endpoint pair. In default mode `Port_output` is reported only when a participating driver is itself a crossing source (its raw value fans out past the synchronizer); other multi-domain outputs, `Port_input` and the structural port inventory are extended-only. |
| `Ac_cdc01`, `Ac_cdc02` | Look for a capture selector, a repeated path from the same source, and the operation before capture. An unsynchronized violation retains its severity. |
| `Ac_cdc03` | Inspect the first common receiving bit, operation, data/control roles, originating clocks and path depths. Independent chains for the same source bit also merit review, even without a later join. A join is reconvergence only when the arrivals share a launch domain (or related/exclusive launch clocks): arrivals launched from asynchronous domains had no common-launch coherence to lose, so their join is ordinary receiving-domain logic. |
| `Ac_cdc04` | Multiple bits of one register reach the receiving domain through a bus or split chains. A Gray-like name alone no longer bypasses the check. Review the structural encoding evidence and transfer protocol. |
| `Setup_clock`, `Setup_port`, `Setup_constraint` | Check SDC targets, ambiguous or cyclic generated masters, period and relationship conflicts, unused YAML outputs, skipped groups, and ineffective or repeated delay constraints. |
| `Setup_false_path`, `Setup_cell`, `Setup_blackbox` | Check exception direction, uninstantiated or conflicting cell declarations and unresolved module boundaries. A timing exception cannot establish safe transfer. |
| `Setup_trace` | `path` groups FF inputs and outputs with the same incomplete bit evidence. `trace_issues` identifies possible feedback, a bit-route limit, a walk expansion limit or a bounded memory write expansion. The HTML inspector can open an example stopping point with `--rtl-context`. |

## SGDC review

Combining [SGDC](cli-help.md#sgdc-clock-declarations) with
`--extended-checks` enables the following checks. Inspect the new
violations before using this combination in a gate. The
[RTL comparison](benchmarks/spyglass-structural-2026-12-22.md)
lists the matched sites and the remaining differences.

* `Reset_release` reports a violation per unprotected receiving clock
  when a declared reset reaches independent domains directly. The
  `path` lists the receivers and an inverted branch can name the local
  net. A complete release chain does not count as another raw domain.
  A single raw domain still needs an external recovery/removal contract.
  `Reset_duplicate` also flags parallel first stages sharing the reset.
  For a packed first stage, only lanes reaching the next capture count.
  Padding and unused bits do not establish parallel chains.
  This review includes scalar input chains and clock-local parallel
  copies with the same reset. A fixed XOR inversion can preserve the
  release risk even when the data no longer forms a simple copy.
  Blocking or delayed writes cannot establish a release chain.
* `Port_unsync` identifies each unprotected receiver of an input range
  shared across independent clocks. `Port_sync` records a scalar, a
  selected bit or a whole packed vector reaching an isolated first
  stage and consecutive unconditional copies. Simple wire aliases and
  direct child inputs can preserve the proof. A second driver, an opaque
  terminal or an early tap prevents it. A later stage can reorder bits
  by concatenating constant slices of the previous register when each
  input bit occurs exactly once. Gaps, overlaps, dynamic indices and
  operators do not qualify. For constant slices with a gap or overlap,
  `lane_evidence` can show how often each input lane was copied. It can
  also distinguish a bit captured by a scalar second stage or a slice
  exposed before that stage. On FF crossings, masked operations and
  qualifiers that read payload slices can leave several separate
  [ranges with different protection](schema/cdc_report.md). This evidence
  leaves the whole-bus violation in place.
  The shared-input summary stays at CAUTION for a bus because
  per-bit synchronization cannot prove coherent arrival. A mixed-domain
  `Port_output` is a violation.
* `Port_logic_chain` identifies two register stages after a scalar
  bitwise AND, OR or XOR involving an input. This INFO record gives
  no synchronization credit. Check the first stage for glitches.
  A direct expression or wire combining two distinct primary inputs with bitwise
  AND, OR or XOR before a chain can also trigger `Ac_cdc02`. Its `path`
  lists both inputs. If SGDC supplies both input clocks, svlens skips
  this hazard only when both launches and the first capture match
  pairwise, including clock-group exceptions. The chain remains visible
  as `Port_logic_chain`. The glitch hazard and an unproven shared input
  can refer to the same receiver.
* Multiple launch paths feeding combinational logic before the same
  synchronizer raise `Ac_cdc02` to a violation. A packed reduction can
  join two lanes of one synchronized bus. `Ac_cdc03` names the first-stage
  bits and the output bit where they meet.
* `Bus_coherency` asks for skew and transition checks even when the Gray
  encoding is structurally proven. For a shared primary input, a full
  per-bit chain gets a separate CAUTION when an independent domain uses
  the same whole bus through logic before its next capture. This names
  each isolated receiver alongside the shared `Port_input` review and
  the other branch's `Port_unsync` violation.
  An OR or XOR with a literal zero
  prefix can leave upper lanes unchanged. The rationale can identify
  these packed offsets while the unprotected transfer remains a violation.
  This partial evidence does not promote a complete bus to synchronized.
* When an entire register crosses but its only second capture reads a
  fixed slice, a separate `Ac_cdc01` VIOLATION identifies the packed
  offsets without a second capture. The chain record describes the
  copied slice. Check whether synthesis removes the unused lanes before
  interpreting the structural finding as a functional hazard.

## Evidence and limits

The general data-flow analysis preserves field positions through a
conditional between a packed struct and a same-width flat vector when
both operands are direct names. A partial read keeps every selector bit
and the corresponding data lanes. Computed operands, resizing and
other layouts can still contribute conservative dependencies.

* Both modes check whether the next synchronizer stage samples the
  captured bits. A disjoint lane cannot establish a second stage. An
  exposed first-stage output warrants `Ac_cdc05` review even if another
  path reaches a second stage. This includes the first bit of a packed
  shift register exposed through a parallel output. Consecutive copies
  of one-bit packed struct fields in a whole-register concatenation can
  form a shift chain. Extended checks also look for duplicate first
  captures in separate lanes of a packed register.
* A payload that also feeds its own synchronized enable needs disjoint
  source bits on the two paths. Missing bit evidence keeps the data alert.
  An enable that qualifies a bundled data transfer must have reached the
  required synchronization depth. A first sample of a top-level input
  cannot serve as a settled qualifier, including when combined with a local
  register through a wire or a child module. Whether the source holds the
  data is a [separate check](schema/cdc_report.md#payload-hold) that also runs
  without extended checks.
* Gray encoding requires a matching counter, capture domain, update guard,
  reset root and asserted level, or a [proof](schema/cdc_report.md) that one bit
  changes at a time. Both modes reject a known binary counter
  or a mismatched encoder even when the register name contains `gray` or
  `gry`.
* If bit tracing cannot map a combinational dependency to a receiving
  lane, a downstream copy alone cannot establish a synchronizer.
  Review the affected crossing and any `Setup_trace` entries.
* A copy of the captured data cannot synchronize an asynchronous enable,
  address or mux selector. This also applies when one register supplies
  both data and control. A runtime-indexed write cannot serve as either
  stage of a two-flop synchronizer. A proven bit-for-bit copy in a bounded
  loop can still count as a stage.
* Both modes check which sources can reach an indexed write. A true
  guard can select one branch of a mux or a default-zero request block.
  If a priority loop copies an entire packed request, rows with a constant
  zero write bit cannot supply the write address or data. Arbitration
  controls, independent masks, other writes and reads remain separate.
  The checker can split one mutually exclusive choice into at most eight
  possible writes. It drops a source only if every feasible choice excludes
  it. Earlier reads of a temporary in the same block retain their own
  dependencies. Each choice has a budget of 64 levels and 2,048 steps for
  guard facts and 4,096 signal-slice states for reachability. Additional
  choices or incomplete traces can leave extra dependencies.
* Fixed-size arrays of integral elements use the full storage width for
  bit tracking. A dynamic read may select several rows while the receiving
  bit remains known. FIFO pointer synchronization alone cannot establish
  that the data is stable at capture.
* For a variable `+:` or `-:` read, fixed unsigned address bits can
  restrict the possible windows, including overlapping ones. The walk
  tracks up to 256 candidates across nested dimensions. An unknown
  range or a partially out-of-bounds window keeps a conservative
  dependency. A repeated address bit can drive multiple mux levels.
  The [indexed read cases](../bench/cdc_structural/routes/index_reads/README.md)
  compare settled values and mapped Q/D pins separately. Synthesis can
  introduce extra mux inputs when converting a declared index to a
  packed offset. Check the target netlist for these paths.
* Signed child outputs replicate the sign bit on extension. Unsigned
  extension contributes no FF dependency in the padded bits. Simple
  constant bit masks up to 4,096 bits can exclude inactive inputs.
* Plain copies carry packed offsets from the least significant bit through
  slices, fields, concatenations and ports. Simple vector port endpoints use
  declared indices. Arithmetic, reductions, dynamic selects, unknown indices
  and opaque expressions may conservatively mix bits. The graph follows
  possible influences and does not prove reachability under protocol constraints.
* The same-domain walk follows new bit ranges until they have been seen.
  It retains a first join witness per crossing. A joined pair can produce
  one finding for each original crossing, preserving its waiver identity.
  The witness names the common receiving FF or top output. Intermediate
  combinational gates may be absent from the path. A stronger existing
  finding can keep its rule while the join appears in `rationale`.
  Signals combined before a single capture bit share that synchronizer.
  For a registered sync cell, a visible scalar first stage and a verified
  internal copy can provide a join witness even when the cell input bit
  mapping is unknown. This leaves the cell classification unchanged.
  A data/control join calls for review of data stability and pulse spacing.
* Supplemental hierarchy walks cache partial results on cycles. They limit
  expansions to 100,000 per walk, one for each output, and incoming bit
  dependencies to 4,096 per merge. The search for a first stage that an
  output shows has no such limit. Large replications and dynamic array
  selections can fall back to whole-value dependencies. Unresolved
  synchronizer bit mappings are recorded in the crossing rationale. A
  missing witness cannot establish safety.
* A clock declaration on a gate input pin takes precedence over upstream
  aliases. Gate-enable checks compare the receiving clocks pairwise.
  Logic between stages interrupts the copy chain. For a serial shift
  register the selected tap determines how many stages the enable passed.
  `--ignore-gated` keeps these enable findings.
* Gate level propagation handles one-bit expressions up to depth 64.
  Use elaboration parameters for static modes. Unknown controls remain
  review inputs. Explicitly trusted cells and the supported SDC and clock
  YAML subset retain their existing meaning.
* Release recognition checks structural patterns including constant heads,
  discrete stages and selected taps of packed shifts. Timing, recovery and
  removal, data hold, glitch occurrence, reset sequencing and physical skew
  require additional constraints, timing analysis or functional verification.

## Reference topics

The table maps structural topics reviewed in the Clock/Reset Rules Reference
Guide (P-2019.06-SP2) to local checks. Reference names identify topics only.
svlens keeps its own rule IDs and semantics. The mappings do not imply
one-to-one coverage or a comparison against a commercial run.

| Review group | Reference IDs | Local evidence |
|---|---|---|
| Same-clock RDC | Ac_resetcross01, Ar_resetcross01, Setup_rdc01 | `Rdc_crossing`, `rdc_matrix` |
| Release | Ar_cross_analysis01, Ar_asyncdeassert01, Ar_syncdeassert01, Ar_sync01, Ar_unsync01, Reset_sync02, Reset_sync04 | `Ac_cdc06`, `Reset_release`, `Reset_duplicate` |
| Reset logic | Reset_info05, Ar_converge01, Ar_converge02, Reset_check07 | `Reset_logic`, `Reset_data` |
| Gate control | Clock_glitch01, Clock_glitch02, Clock_glitch05 | `Clock_enable`, `Ac_cdc05` |
| Independent chains | Ac_coherency06, Ac_conv01, Ac_conv02, Ac_conv03 | `Ac_cdc03` |
| Reset consistency | Reset_check02, Reset_check03, Reset_check04, Reset_check09, Reset_check10, Reset_check11, Reset_overlap01 | Reset cone dependencies, style, polarity and non-reset use |
| Setup and constants | Clock_info03a, Clock_info03b, Clock_info03c, Reset_info09a, Reset_info09b, Setup_clockreset01, Setup_port01, Setup_blackbox01, Clock_info18 | Clock provenance, constant drivers, missing targets and unresolved boundaries |
| External ports | Clock_sync05, Clock_sync06 | First captures and last drivers by bit |
| Bus consistency | Clock_sync08a, Ac_cdc08, Ac_conv04, Ac_conv05 | `Ac_cdc04`, duplicate lanes, control use and encoding evidence |
| Data logic | Ac_glitch01, Ac_glitch02 | `Ac_cdc01` and `Ac_cdc02` rationale |
| Clock tree | Clock_info05, Clock_info05a, Clock_info05b, Clock_info05c, Clock_info05d, Clock_glitch03, Clock_glitch04, Clock_converge01, Ac_converge01, Clock_check01, Clock_check03, Clock_check04, Clock_check05, Clock_check07 | Mux inputs, clock drivers, phase, edge and divider checks |
| Coverage | Clock_info01, Clock_info02, Clock_info06, Clock_info07, Clock_info15, Clock_info17, Clockmatrix01, Derived_clocks_info, Reset_info01, Reset_info02, Derived_resets_info, Clock_Reset_info01, Ar_resetcross_matrix01, Ac_crossing01, Ar_syncrstTree, Setup_clock01, Setup_req01, Ac_topology01 | `structural`, `domains`, `reset_usage` and path evidence |
| Configuration | Ac_clockperiod01, Ac_resetvalue01, Setup_check01, Setup_CGC, FalsePathSetup, SyncCellSetup, Ac_sanity03, Ac_sanity04 | Supported SDC/YAML consistency checks and reset tie-off review |

Run the focused regressions with
`ctest --test-dir build -R '^cdc_(boundaries|reset_rules|clock_rules|reconvergence)$' --output-on-failure`.
