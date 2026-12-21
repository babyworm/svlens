# cdc_report.json schema contract (stable-now)

This document records the **stable-now** Phase 1B contract.
Additional confidence / rationale fields remain provisional until CDC analytical-trust
milestones freeze them.

`svlens cdc --format json` (or `all`) writes this file. svlens cdc analyzes
only the design hierarchy under `--top`; flops, clocks and crossings of other
modules in the sources are not reported.

## Top-level keys
- `version` -- report format version, `"1.6"` (see [Versions](#versions))
- `tool_version` -- svlens version that wrote the report, e.g. `"0.4.0"`
- `summary`
- `source_groups`
- `divided_clock_pairs` lists open divided CAUTIONs by directed edge pair.
- `structural` (only with `--extended-checks`)
- `domains`
- `reset_usage`
- `crossings`
- `unused_waivers` -- waiver-file entries that matched no crossing (always
  present; `[]` when none)
- `unused_clock_phases` lists unmatched divided-clock declarations.
- `unused_declarations` -- signal declaration entries that matched no eligible
  asynchronous VIOLATION/CAUTION (always present; `[]` when none)

## `summary`
- `violations` -- crossings with category `VIOLATION`
- `cautions` -- crossings with category `CAUTION`
- `conventions` -- crossings with category `CONVENTION`
- `info` -- crossings with category `INFO`
- `waived` -- crossings with category `WAIVED`

The exit code is `violations` (plus `cautions` with `--strict`), capped at
254; see [`cli-help.md`](../cli-help.md#exit-codes).

## `source_groups[*]`

Every crossing in `crossings`, folded by its exact `source` signal: one
entry per distinct source, worst first (by `violations`, then `cautions`,
`conventions`, `info`, `waived`, ties by source name). Always present;
`[]` when there are no crossings. The Markdown report shows the same
folding as a "Findings by Source" table (top 20 sources with findings).

- `source` -- the crossings' `source` value
- `violations`, `cautions`, `conventions`, `info`, `waived` -- crossings
  from this source in each category; each field sums over all groups to
  the matching `summary` count
- `total` -- the five counts summed

This is a triage index only. Grouping changes no classification, severity
or exit code, and no crossing is removed or merged: a source with 5,220
`VIOLATION` rows (an async FIFO storage flop whose value re-crosses into
thousands of sinks) still has all 5,220 rows in `crossings`, plus one
`source_groups` entry with `violations: 5220`. Read a large group as
"review this source once, then waive or fix it", not as proof that its
crossings share a cause.

## `divided_clock_pairs[*]`

Each row groups open divided CAUTIONs by `source_domain`, `dest_domain`,
`source_edge` and `dest_edge`. Rows sort by descending `cautions` and then
by these four fields in order. `phase_id` is the matching declaration ID
or null. The sum excludes waived findings. The list includes named
request/acknowledge port reviews when their clock domains are divided.
It is empty when no such CAUTION remains.

## `structural`

The optional [extended checks](../cdc-extended-checks.md) add an inventory of the
elaborated design before waiver application and gated-crossing filtering.

- `flops` counts classified FF nodes.
- `clocks` gives each used or declared source, its `origin` (`sdc`, `sgdc`,
  `yaml`, `derived` or `inferred`), signal, master, FF count and nullable period in ns.
  SGDC clocks include `domain` and `edges_ns` (rise and fall times) when specified.
  A clock tag replaces the source name while `signal` retains the physical path.
- `clock_matrix` and `reset_matrix` count directed physical FF edges by
  clock domain and by local reset pin respectively. Each entry has `from`,
  `to` and `edges`. An absent pin is an empty string.
- `rdc_matrix` counts only same-clock RDC candidates. It groups the
  effective reset roots with active polarity after resolving aliases and
  inversions. `none` denotes a receiver without an effective async reset.
- `reset_clocks` counts classified FFs by reset pin, clock and async flag.
- `ports` lists top input and output ports and the domains of their first
  captures or last drivers. An empty domain list means no data or control
  endpoint was resolved. Clock and asynchronous reset pins are separate.
  For a scalar output reached by a unique chain of transparent aliases
  from an FF with a declared SGDC reset, `driver_aliases` lists the
  internal FF first and the intermediate alias names in order toward
  the output. A mux, inversion or ambiguous driver breaks this evidence.
  The receiver group in the report can include this output name.
  The FF endpoint used for waivers stays unchanged.

## `domains[*]`
- `name`
- `source` -- clock source name for this domain
- `root_source` -- top-level clock provenance when structurally established;
  otherwise empty. A unique equal root on both domains is divided/related
  evidence (below), not a CDC safety classification.
- `period_ns` -- finite positive period attached to this domain's clock source,
  or `null` when unknown. A declared/derived period is timing context, not a
  measured delay or a CDC safety classification.

## `reset_usage[*]`

- `signal` -- reset path observed at FF sinks
- `asynchronous` -- whether any sink uses it asynchronously
- `polarity` -- `active_low`, `active_high`, or `mixed`
- `ff_count` -- number of FF nodes using this reset
- `dest_domains` -- sorted destination-domain names
- optional `driver_ff`, `source_domain` (provisional) -- emitted together only
  when every sink resolves to the same unique FF with a known source domain.
  Supported routes include direct assignments/ports, simple one-bit inversions
  (including one unconditional `always_comb` assignment), and one fixed-selected
  vector bit feeding a scalar reset port. A distinct FF driving that indexed
  output bit can also be identified without choosing a sibling bit's driver.
  Omission means the driver is
  unresolved or conflicting, not that the reset is safe.
- optional `driver_inverted` -- emitted with unique driver provenance when
  every sink agrees on inversion parity from the FF output to the reset pin:
  `false` for direct/even inversions, `true` for odd one-bit inversions.
  Conflicting parity omits the driver and parity fields. It does not prove
  reset assertion/deassertion timing or a safe RDC protocol.
- optional `conditional_muxes` -- sorted structural candidates reachable
  backwards from the reset sink through direct, selected-bit, and inversion
  aliases. Each object has exact hierarchical `output`, `input0`, `input1`,
  and `select` port paths of a signature-checked `prim_clock_mux2` or
  `prim_generic_clock_mux2`. The mux itself is nontransparent: both inputs
  are candidates, not a chosen runtime branch or a unique reset driver. A
  reachable mux also blocks `Ac_cdc06` from claiming a unique FF through a
  separate direct alias path.
  Optional `input0_source`, `input1_source`, and `select_source` give the
  immediately connected hierarchical net or constant-selected integral
  element when that expression is structurally direct. Optional sorted
  `input0_dependencies`, `input1_dependencies`, and `select_dependencies`
  list runtime signals read by a computed expression instead; they are
  may-influences, not direct bit correspondence. Width- or state-changing
  casts are not transparent aliases. An absent source/dependency field is
  unresolved, not a tie-off or proof of independence.
  Optional `selected_input: 0|1` means the mux selector evaluates to a known
  elaboration-time value; reset-driver tracing follows only that input. A
  selector that is runtime-dependent or X/Z leaves this field absent and
  blocks a unique FF claim. A `driver_ff` can coexist with a known-selected
  mux only when its selected input independently resolves to a unique FF;
  an unrelated direct FF alias cannot stand in for an external selected
  branch. This still does not establish reset deassertion safety. Competing
  immediate drivers and cycles remain unresolved.
  Optional `input0_candidate_ffs` and `input1_candidate_ffs` list sorted
  `{path, domain?, inverted?}` FF ancestors of each structurally traceable
  input. `inverted` is parity from that FF output to the mux input, not to
  the downstream reset sink. If both direct and inverted paths reach the same
  FF, `inversion_ambiguous: true` replaces `inverted` rather than choosing one.
  Runtime selectors may list candidates on both branches; a fixed selector
  lists candidates only on its selected branch. These are candidates, not
  `driver_ff` for the mux output. A scalar `~` or `!` at an input is traced
  as a reset-only inversion, while wider inversions and other computed
  expressions can have no listed FF despite reading one. The trace stops at
  FF boundaries and does not merge clock domains.
- optional `conditional_mux_trace_truncated: true` -- traversal reached the
  4,096-node bound; candidate muxes or FF ancestors may be missing from this
  record.

## `reset_usage[*].conditional_muxes[*]`
- `output`, `input0`, `input1`, `select` -- hierarchical port paths of the mux
- optional `selected_input` -- `0` or `1` when the selector is known at
  elaboration
- optional `input0_source`, `input1_source`, `select_source`
- optional `input0_dependencies`, `input1_dependencies`,
  `select_dependencies`
- optional `input0_candidate_ffs`, `input1_candidate_ffs`

## `reset_usage[*].conditional_muxes[*].input0_candidate_ffs[*]`
- `path` -- hierarchical FF path
- optional `domain` -- the FF's clock domain, when known
- optional `inverted` -- inversion parity from the FF output to the mux input
- optional `inversion_ambiguous` -- `true` in place of `inverted` when both
  parities reach the FF

## `reset_usage[*].conditional_muxes[*].input1_candidate_ffs[*]`
- `path`
- optional `domain`
- optional `inverted`
- optional `inversion_ambiguous`

This is a sink-side reset inventory with limited registered-driver and mux
topology evidence. It does not trace the full reset tree or classify all
reset-domain crossings.
Separately, `Ac_cdc06` reports (as a VIOLATION) a
unique FF-generated asynchronous reset reaching a functional flop in a
different clock domain
through direct assignments, directed module ports (including scalar reset
fields of packed structs), exact hierarchical
references, or simple one-bit inversions.
A one-bit inversion in a net initializer or assignment affects reset
polarity only. Conditional logic and conflicting polarity can prevent
resolution.

For an async-assert / sync-deassert chain, the first scalar stage loads
the opposite of its reset value and feeds only its successor. Later stages
copy their predecessor unconditionally on the same clock edge. All stages
must share the reset driver, effective polarity and reset value. The proof
requires nonblocking writes and unambiguous connections. An extra consumer
of the first stage, including a clock or reset pin, blocks the exemption.

A two-edge block can meet these conditions even if its reset has an
unfamiliar name. The asserted branch must match the event edge. Only the
proven control crossings are removed. Independent data uses and consumers
that bypass the chain stay subject to CDC checks. A lone stage still needs
review. This structural check cannot establish external reset lineage,
recovery or removal timing, or reset sequencing.
The fixed-selected vector-to-scalar route is not a complete reset-array tree.
Dynamic selectors, duplicate FF paths, and nontransparent reset logic stay
unresolved; a selected bit does not establish timing or mode safety.

## `crossings[*]`
- `id` -- `<CATEGORY>-<n>` (for example `VIOLATION-1`, `INFO-3`; clock-mux
  records read `VIOLATION-CLKMUX-<n>`, named req/ack reviews
  `CAUTION-REQACK-<n>`). Each series is numbered from 1 in report order,
  without gaps (`--ignore-gated` removes its records after numbering).
  Waived crossings are then renumbered `WAIVED-<n>`; their former id is in
  `waiver.original_id`. A declaration-downgraded crossing continues the
  `INFO-<n>` series after the highest structural INFO id; its former id is
  in `declaration.original_id`, and the VIOLATION/CAUTION series keeps the
  gap, as with waiving.
- `source` -- for `Ac_cdc09` clock-as-data cautions, the resolved hierarchical
  clock-net path when available, rather than an unscoped leaf name. For
  `Ac_cdc05` clock-mux records, the hierarchical clock net driven by the mux;
  `source_domain` is then empty and `rationale` explains the finding.
- `dest`

A flop's path in `source` and `dest` is the hierarchical path of the scope
whose always block writes it, then the variable name. Generate scopes are
named as in SystemVerilog hierarchical names: the block label (`g_a`), a loop
entry's label and index (`g_ch[0]`), and `genblk<n>` for an unlabeled block
(`genblk2[0]` for an entry of an unlabeled loop). A variable declared outside
the generate scope that writes it is one flop per writing scope: `q[i]`
written in loop `g_ch` is `top.g_ch[0].q`, `top.g_ch[1].q`, and so on. A read
of `q` is fed by the flops that write the bits it reads: `z <= q` crosses
from both, `z <= q[1]` from `top.g_ch[1].q` only. This also holds in the
module body or a generate scope that writes other bits of `q`, in a scope
nested inside one, and through a module-level assign; only the bits the
reading scope writes come from its own flop. Limit: a child instance in a
generate scope that writes part of `q`, with `q` or a slice of it on an input
port, is fed by that scope's flop alone; crossings from the other writers are
missed. Before v0.4.0 a loop entry was `genblk<slot>`, shared by every loop.

- `source_domain`
- `dest_domain`
- `source_root_domain`, `dest_root_domain` -- top-level clock provenance when
  established through direct aliases or recognized single-input clock
  gates/dividers; empty when unresolved or ambiguous. Equal root labels do
  not imply the local domains are synchronous or safe to cross.
  A structural `gated` classification requires matching edges and a unique
  path from both clock pins to one origin through aliases, ports and at least
  one low-latched AND gate. The enable latch must open while that same clock
  is low. A `prim_clock_div` output or explicit generated-clock target starts
  a new branch. An unrecognized driver, mux, inversion or conflicting drive
  blocks this inference. Explicit asynchronous groups take precedence.
  These paths remain visible as low-severity `INFO` unless `--ignore-gated`
  removes them. They do not contribute to asynchronous fanout or require a
  synchronizer. Gate timing and transfer stability are unverified.
- `capture_conditions` -- signals in conditions guarding assignments to the
  destination FF. This is a review inventory, not proof that the enable is
  synchronized or that source data is stable when captured. A conditional
  wide-bus async crossing can carry an `Ac_cdc08` recommendation while
  remaining a `VIOLATION`.
- `path` -- list of the combinational signals between source and
  destination (`[]` for a direct flop-to-flop connection). For shared
  `Port_input` and raw declared `Reset_release` groups it lists the
  receiving FFs. When a receiver also has proven top-level output
  aliases, these names follow the FFs. The optional `receiver_count`
  is the number of FFs before that suffix. Resolve an alias to its FF
  using `structural.ports[].driver_aliases[0]`. No alias is a new FF,
  a separate finding or a new waiver target.
- `category` -- `VIOLATION`, `CAUTION`, `CONVENTION`, `INFO`, or `WAIVED`
- `severity` -- `high`, `medium`, `low`, `info`, or `none`. A waived crossing
  keeps its severity.
- `sync_type` -- see [Recognized `sync_type` values](#recognized-sync_type-values)
- Optional `lane_evidence` gives partial structural evidence on a
  data or shared input violation under `--sgdc --extended-checks`. The array
  partitions the destination in increasing offset order. Each entry has
  integer `source_lo`, `dest_lo` and positive `width`, pairing the two
  ranges in order. Offset zero is the least significant packed bit, even
  for ascending or nonzero-based declarations.
  - `kind: unsafe` marks lanes without the indicated protection.
  - `kind: enable` gives the hierarchical `witness` of the synchronized
    enable. Payload ranges that also feed the qualifier remain unsafe.
    The other bits still require a hold-time and protocol check. Any
    combinational hazard in the qualifier is reported separately.
  - `kind: chain` names the second receiving flop in `witness`. The
    first capture copies the whole source. For FF transfers, OR or XOR with
    literal zero bits and AND with literal one bits preserve those positions.
    Several disjoint ranges may survive. This two-stage evidence is omitted when
    `--sync-stages` requires more stages. Skew still needs review.
  - `kind: inverted` identifies a constant XOR with one at the second
    capture given by `witness`. The bit has a single structural source
    with reversed polarity. Check whether the downstream logic expects it.
  - On `Port_unsync`, offsets pair the port with its first receiver.
    `copies` counts uses of each first-stage bit in a fixed-width
    concatenation at the isolated second hop. One use gives `kind: chain`
    and a `witness` even when the bit moves. Zero (missing) and two or
    more (duplicated) give `kind: unsafe`. Shared bus skew still needs
    review. A first-stage slice exposed at a primary output can instead
    name that output as the unsafe range's `witness`.
  - Missing evidence has no safety implication. Multiple load branches,
    ambiguous bit mappings, early taps and insufficient stages can prevent
    a partition. The whole crossing retains its violation, with
    `sync_type: none`, before any explicit declaration or waiver.
- optional `sync_stages` -- integer; counted synchronizer stages. Stage 1 is
  the recognized capture flop. A control-only dependency (enable, case
  selector or address) does not start a chain. Control uses count as fanout.
  Stage 2 is a flop on the destination clock
  that the capture flop feeds directly, with no logic in between, whose data
  is the capture flop alone (an `if` enable or a `case` selector aside). It
  forms the recognized pair with the capture flop and need not be a plain
  copy: it may be enabled, written in `case` items, or read only part of the
  capture flop, and the capture flop may also feed other flops (that makes
  the crossing an `Ac_cdc05` VIOLATION). Each further stage (3 and up) is a
  flop on the destination clock, fed directly by the previous stage at the
  same width, with the previous stage driving no other flop, that is a plain
  copy of it: on every pass through its always block, outside the branch its
  recognized asynchronous reset runs, every bit is written; the last write to
  each bit either copies the same bits of the previous stage unchanged or
  sets a constant; and every bit is copied on some pass. The last write
  wins: `s3 <= s2; s3[0] <= 1'b0;` is not a stage, and neither is
  `s3 <= s2; s3.a <= 1'b0;` (a write to a packed struct member writes that
  member's bits). svlens follows if/else, case items (with their default;
  without one, the pass on which no item matches writes nothing), constant
  conditions, for loops with constant start, stop and step, and foreach loops
  over fixed ranges (up to 1024 iterations). A loop svlens cannot count,
  break/continue/return/disable, or a user task or function called as a
  statement makes the flop no stage; system tasks such as `$display` do not.
  A flop left out of its recognized asynchronous reset branch still counts
  (it holds only during that reset). A flop left out of a synchronous reset
  or clear branch holds like an enabled flop and does not count. A
  synchronous reset or clear to a constant in the stage's own writes is
  allowed. A self-shift register (`q <= {q[N-2:0], d}` or `q[i] <= q[i-1]`)
  as the capture flop counts its N elements only when nothing but the
  element shifted out last is read; the flop after it may then be one
  element wide. A deserializer read in parallel, an enabled shift or a shift
  register that is itself a port counts 2 when the pair qualifies. XOR/LFSR
  feedback does not qualify as a direct shift. From stage 3
  on, an enabled flop, an observer flop on one bit of the synchronized
  value, and an edge detector's delay flop are not stages. `--sync-stages N`
  compares against this count. Present only when a chain was counted; absent
  for `none`, `sync_cell` and `mux_sync` except that extended `Reset_release`
  reports can record the release stage count with `sync_type: none`. `sync_type` and `sync_stages`
  always agree for flop chains, including the `Ac_cdc12` quasi-static hint
  record.
- `rule` -- the rule id (`Ac_cdc01` ... `Ac_cdc14`, a convention rule or
  an [extended rule](../cdc-extended-checks.md#interpreting-the-findings)).
  When `--sync-stages` makes a short chain a VIOLATION, `rule` keeps a more
  specific rule the crossing already had (`Ac_cdc02`, `Ac_cdc03`,
  `Ac_cdc04`, ...); `Ac_cdc01` is used only when none applies. The
  recommendation then starts with `[Ac_cdc01] Synchronizer has N stages but M
  are required (--sync-stages M); ...`. An `Ac_cdc12` quasi-static hint record
  repeats the crossing's `sync_type` and `sync_stages`, but `--sync-stages`
  never makes it a VIOLATION; the crossing's own record carries the
  requirement.
- `recommendation` -- for an unsynchronized multi-bit async crossing, this points to a
  coherent bus-transfer scheme rather than independent per-bit 2FFs; it does
  not verify a bundled-data hold interval, Gray constraints, or FIFO protocol.
  For a single-bit unsynchronized crossing, it asks for clock-relationship and
  signal-semantics review before suggesting a level synchronizer or event
  transfer; neither capture assumptions nor mode-dependent timing are proven.
  When combinational logic (including an `assign` alias) feeds a crossing
  that has no synchronizer, the crossing stays an `Ac_cdc01` VIOLATION with
  severity `high`, and its recommendation ends with `[Ac_cdc02, Ac_glitch01]
  combinational logic also feeds this crossing: register the value in the
  source domain before synchronizing it`. Only logic in front of a
  recognized synchronizer makes an `Ac_cdc02` CAUTION. In an extended
  SGDC run, multiple launch paths at this capture raise it to VIOLATION.
  See [SGDC review](../cdc-extended-checks.md#sgdc-review) for
  `Bus_coherency`, `Port_sync`, `Port_unsync`, and reset receiver groups.
  For these port findings, `source` is the input or bit range and
  `dest` is the first receiving FF. A `Port_sync` record includes
  `sync_stages` and the chain type. A `Port_logic_chain` INFO record
  lists the first and second registers in `path`, sets `sync_type` to
  `none` and omits `sync_stages`. A full-vector input uses its declared
  range in `source` and one row per receiving register. An input-side
  `Ac_cdc02` lists the combining ports in `path`. A partially copied bus
  can have both a chain record and an unsynchronized `Ac_cdc01` with the
  same FF endpoints. Read the packed offsets in `rationale` before
  grouping these records.
- `relationship` -- one of `asynchronous`, `same_source`, `divided`,
  `physically_exclusive`, `logically_exclusive`, `gated`, or
  `not_applicable` (single-clock records such as `Ac_cdc05` clock-mux
  findings). Extended checks can also use `reset`, `port_boundary` or
  `unknown`. Never empty. `asynchronous` is declared (SDC
  `set_clock_groups -asynchronous`, clock YAML `async`) or assumed for two
  clocks with different root sources that nothing relates; the clocks' names
  do not change it (before v0.4.0 a clock not named like one read
  `inferred_asynchronous`). `divided` is declared (SDC
  `create_generated_clock` master chain, clock YAML) or inferred when both
  clocks resolve uniquely to the same structural root through recognized
  divider/gate structure; an explicit asynchronous declaration wins over
  that inference, and an ambiguous root proves nothing. A divided label
  leaves an unsynchronized crossing at `CAUTION` for phase/setup/hold
  review; related clocks do not prove a safe capture. An exclusive label
  by itself leaves an unsynchronized crossing at `CAUTION`; it is not a CDC
  waiver or proof that data cannot be captured across a mode change.
- `rationale` -- human-readable string explaining why the relationship
  was inferred or asserted
- `timing_basis_ns` -- nullable number; the destination clock period when
  known, otherwise the source period, in nanoseconds. A period may be derived
  from a uniquely resolved SDC generated-clock divide/multiply chain or a
  recognized unconditional or reset-only RTL toggle divider. Periods can add an `Ac_cdc08` fast-to-slow
  review hint, but do not include phase or path delay and cannot prove safe
  capture timing.
- `sdc_false_path` -- boolean; an exact directional clock-name match for an
  SDC `set_false_path` whose only options are one `-from` and one `-to`,
  each using `get_clocks`. Pin, port, edge and path filters cannot apply to
  an entire domain pair. A declared clock takes precedence over a
  same-named inferred source for both timing exception fields. The
  flag records a declared timing exception, not measured timing or proof that
  the crossing is synchronized or safe. It does not alter category or severity.
- `sdc_max_delay_constraint_ns` -- nullable number; one finite positive,
  directional clock-to-clock `set_max_delay` declaration when uniquely
  matched. This is a requested upper bound, not measured path delay or proof
  of data stability. It does not alter CDC category or severity.
- `sdc_max_delay_datapath_only` -- boolean; whether the uniquely matched
  declaration specified `-datapath_only` (false when no unique match exists).
- `sdc_max_delay_ambiguous` -- boolean; more than one declaration matches or
  either matched clock name resolves to multiple sources. No numeric bound
  is selected in that case. STA must resolve exception applicability and
  precedence, especially alongside false paths or clock groups.
- `sdc_multicycle_setup_cycles` -- nullable integer; the declared setup
  cycles of a directional clock-to-clock `set_multicycle_path` when
  uniquely matched. A timing exception, not synchronization or proof of
  data stability. It does not alter CDC category or severity.
- `sdc_multicycle_hold_cycles` -- nullable integer; the declared hold
  cycles likewise. Explicit `-hold 0` is preserved. Setup requires a
  positive count. Setup and hold may each appear once per directed pair.
- `sdc_multicycle_start_referenced` -- boolean; whether a uniquely matched
  setup or hold declaration specified `-start`. This aggregate does not
  identify which check uses which reference.
- `sdc_multicycle_setup_reference` and `sdc_multicycle_hold_reference` are
  present only with a corresponding non-null cycle count. Each value is
  `start`, `end` or `unspecified` according to the explicit SDC option.
  svlens leaves implicit defaults to the STA tool.
- `sdc_multicycle_ambiguous` -- boolean; more than one declaration of the
  same kind (setup or hold) matches, or either matched clock name resolves
  to multiple sources. No cycle count is selected in that case.
- `source_edge` and `dest_edge` are the resolved clock domain edges
  (`posedge` or `negedge`) on a crossing with `timing_review`. For an
  opaque primitive they describe the port clock domains. They cannot
  establish internal sampling behavior.
- `clock_phase` is present only on a matching divided CAUTION, including
  one subsequently waived. See [phase fields](#clock_phase-and-unused_clock_phases).
- `timing_review` is an optional list of checks for STA review. The
  following codes have no effect on severity, classification or gating.
  * `phase_missing` or `phase_declared` records whether a divided CAUTION
    has a unique phase match. Verify both waveforms and the enable alignment.
  * `mcp_ambiguous` means the multicycle exception cannot be resolved.
  * `mcp_setup_only` and `mcp_hold_only` flag a missing companion check.
  * For a matched pair, `mcp_reference_unspecified` means at least one
    reference was omitted. `mcp_mixed_references` means they differ.
    `mcp_check_edges` means both explicitly use the same reference.
    Verify setup, hold and data stability for all three cases.
  * `mcp_asynchronous` flags an exception crossing asynchronous domains.
    `mcp_false_path_overlap` and `mcp_max_delay_overlap` flag other
    declarations on the same pair. Check their scope and precedence.
    MCP checks apply to the detected FF paths. svlens does not infer
    an internal FF path through opaque clock ports.
- `fifo_review` is an optional array of protocol review codes on an
  unresolved `Ac_cdc01` memory-to-pipeline path. Codes add context to
  the existing violation. They have no effect on the exit code or
  `fifo_structure`. An explicit declaration retains the codes alongside
  the original category in `declaration`. Without a match the key is absent.
  * `binary_write_pointer` or `binary_read_pointer` indicates a direct
    copy of a binary count into the pointer crossing.
  * `write_pointer_stride` or `read_pointer_stride` indicates an increment
    other than one after truncation to pointer width.
  * `full_guard` or `empty_guard` asks whether the corresponding comparison
    inhibits a memory write or read advance.
  * `fixed_read_address` reports a constant RAM read index.
  * `unconditional_valid` asks whether the first pipeline stage can mark a
    word valid without a read advance. `clear_guard` asks whether a pointer
    clear blocks a read or flushes the valid pipeline.

  This review looks for a power-of-two memory, an unpacked output pipeline,
  two local two-stage chains in opposite directions, and comparisons with
  the remote second stages. It follows paired pointer updates through a
  blocking temporary. It can miss equivalent conditions, alternate encodings,
  multiple writers and more complex pipelines. A guard hint means the
  checker could not establish the expected condition in the supported
  form. A missing hint carries no safety guarantee.
- `fifo_structure` -- nullable object; present when the crossing
  belongs to a recognized async-FIFO structure: one storage memory
  plus equal-width gray pointers (1-bit toggles for a depth-1 memory) synchronized in both directions
  inside one instance scope. Keys: `instance` (the FIFO instance
  path), `role` (`storage` for the memory data path,
  `write_pointer` / `read_pointer` for the pointer synchronizers),
  and `gray_evidence` (`proven`). Both pointer encodings must be
  proven structurally, as described under `gray_code`. Older reports
  may contain `named`. A pointer or function name alone no longer
  qualifies for a FIFO annotation or a lower severity.
  Storage crossings qualify only in the FIFO read domain or a proven
  gated branch with the same sampling edge. An SDC unit copy can
  bridge a clock boundary only if RTL gates or aliases verify each step.
  Inverted, divided, ambiguous or explicitly asynchronous or exclusive
  branches do not qualify. General phase, setup and hold remain STA checks.
  A plain unsynchronized `Ac_cdc01` VIOLATION on that storage path
  normally becomes INFO `async_fifo`. The checker does not prove
  empty/full generation or reset sequencing.
  * `Ac_cdc13` keeps the storage path at CAUTION if the same binary
    counter indexes the memory and the write condition is a proper
    nonempty subset of the pointer enable terms. This requires single
    guarded writes and simple conjunctions of one-bit signals with
    matching polarity. Check whether the missing guard can allow a
    write while full. Other guard shapes remain unverified.
  * Packed pointer stages such as `{tail, pipe} <= {pipe, word}` count
    when the pipe consists of whole words and shifts unconditionally.
    A tap on an intermediate word prevents full stage credit.
- optional `source_file`, `source_line`, `source_column` -- source FF
  declaration location when known (`source_file` is relative to the
  directory svlens ran in when the file is below it, and absolute
  otherwise, never `../`; `dest_file` likewise)
- optional `dest_file`, `dest_line`, `dest_column` -- destination FF
  declaration location when known
- optional `waiver` -- present only on `WAIVED` crossings; see below
- optional `declaration` -- present only on INFO crossings downgraded by a
  `--declare` entry; see below
- optional `sva_assertion_id` -- emitted only when `--emit-sva` successfully
  writes an assertion for this crossing. It is the first assertion label in
  the generated SVA file (flop-chain (`_<N>ff`) stage transfer takes
  precedence when both styles apply).
- optional `sva_assertion_ids` -- emitted when more than one assertion is
  written for the crossing; ordered stage-transfer, FIFO Gray encoding,
  FIFO no-step, req/ack ACK contract, then req/ack-data hold contract when applicable.
  Every label appears in the SVA file.

A flop-chain stage-transfer assertion (`cdc_<id>_<N>ff`, for `two_ff`,
`three_ff` or `n_ff`) is labelled with N equal to `sync_stages`. It checks
each counted stage up to the first one that is not a pure capture (an
enable, logic on the data, a later write overriding part of the copy: a
bit, a slice or a packed struct member), whose copy condition svlens cannot
state (a case item, a multi-bit or compound test, a signal the block writes
with a blocking assignment, or another event of the sensitivity list such
as an asynchronous control not recognized as a reset, e.g. `por_n`), or
that changes width or fans out. At least two stages must be asserted.
Stages under a 1-bit synchronous reset or clear are checked on the clock
edges where it is inactive, using an antecedent sampled at the edge:
`!srst |=> (s2 == $past(s1) && s3 == $past(s2))` (`1'b1 |=> ...` when every
stage copies on every edge). The recognized asynchronous reset stays a
`disable iff`. An assertion that checks fewer stages than the chain has
carries the comment `// Checks stages 1-K of this N-stage chain: stage K+1
cannot be stated as a plain transfer (...)` above it in the SVA file, and its
id keeps the chain's `_<N>ff`. A chain under an asynchronous control svlens
does not recognize as a reset gets no stage-transfer assertion. A stage that
cannot be stated keeps its structural `two_ff`/`three_ff`/`n_ff`
classification, and the stages before it keep their assertion.
The absence of an observed guard is not a proof of unconditional capture,
especially for opaque library cells.

The FIFO Gray property is emitted only for a uniquely identified
`prim_fifo_async` `fifo_wptr_gray_q` or `fifo_rptr_gray_q` FF with a matching
`sync_wptr`/`sync_rptr` destination, width >= 2, known source clock, and
matching asynchronous active-low reset. It mirrors the primitive's one-bit
Gray-pointer transition assertion. It does not prove synchronizer safety,
metastability resolution, or protocol-level data stability.

The `_fifo_no_step` assertion additionally requires a qualified Gray-pointer
crossing and relevant `prim_fifo_async` clock, reset, valid, and ready ports
that are connected, integral, one bit wide, and directionally correct.
At the write/read source clock it checks that no accepted transfer implies
the corresponding Gray pointer is unchanged at the next sample. An
unconnected ready/valid port suppresses only that side's no-step assertion.
The generated signal paths come from the pointer FF's declaration scope,
including generated arrays. This checks pointer gating, not FIFO full/empty
logic, data stability, throughput, or CDC safety. Other FIFO records remain
documentation-only unless a separately qualified assertion applies.

The `prim_sync_reqack` ACK-needs-REQ property is emitted only for a recognized
`src_req_q` FF crossing into the primitive's first `req_sync` stage, with
single-bit source/destination FFs, known destination clock, and matching
asynchronous active-low resets. A directed reset alias must connect the
primitive's `rst_dst_ni` port to the first synchronization FF. It mirrors the
primitive's destination-side
`dst_ack_i |-> dst_req_o` integration contract. It does not assert eventual
ACK, source request hold, data stability, or CDC safety; those require
additional caller and parameter assumptions.

The `prim_sync_reqack_data` hold property is emitted only for a connected
two-clock primitive with all ten clock, reset, handshake, and data ports
connected, matching integral port widths and directions, known positive
`Width`, boolean `DataSrc2Dst` and `EnReqStabA`, and `DataReg=0`. The
`DataSrc2Dst=1` property samples `data_i` on `clk_src_i` and requires a data
change to occur outside a pending request, or with ACK already visible. The
`DataSrc2Dst=0` property samples `data_o` on `clk_src_i` and checks its hold
window around `src_req_i && src_ack_o`, including two previous source-clock
samples. Both use `rst_src_ni` and mirror OpenTitan's primitive assertions;
they are caller obligations, not proof that data remains stable in every
clock window. Buffered (`DataReg=1`), partially connected, and generic
handshake instances get no hold assertion. JSON links the generated
`_data_hold_src2dst` or `_data_hold_dst2src` label on the corresponding
CAUTION crossing without changing its classification.

Generated SVA expressions use AST-declared signal/reset paths and scoped FF
clock paths. The standalone assertion module should be compiled alongside the
design top; successful elaboration does not establish simulation reachability
or prove CDC safety.

## `crossings[*].waiver`

Present only on crossings with category `WAIVED`.

- `id` -- the waiver entry's `id`; empty for `inline_comment`
- `source` -- `waiver_file` (a `--waiver` entry) or `inline_comment` (a
  `// svlens: waive` comment on the destination FF declaration)
- optional `crossing` -- the entry's `crossing` glob, when given
- optional `pattern` -- the entry's `pattern` glob, when given
- `reason` -- the entry's `reason`; empty for `inline_comment`
- `owner` -- empty when not given, and always for `inline_comment`
- `date` -- empty when not given, and always for `inline_comment`
- `original_id` -- the crossing's id before waiving (e.g. `VIOLATION-1`)
- `original_category` -- the category before waiving

An inline comment needs a non-empty `reason:` to waive anything, but the
report does not copy it: for `source: inline_comment`, `id`, `reason`,
`owner` and `date` are empty strings, and the reason stays in the source
comment. (conn's inline waivers do record their reason; see
[`connect_report.md`](connect_report.md).)

## `unused_waivers[*]`

Waiver-file entries that matched no crossing in this run (also warned about
on stderr). Every entry that matches a crossing counts as used, even when an
earlier entry already waived it.

- `waiver_id`
- `crossing` -- empty when the entry used `pattern`
- `pattern` -- empty when the entry used `crossing`
- `reason`
- `owner`


## `crossings[*].declaration`

Present only on crossings a `--declare` entry downgraded from an
asynchronous VIOLATION/CAUTION to INFO. The downgrade rests on the
designer's declared intent, not on structural evidence; the crossing's
`rationale` reads `declared: <kind> (<id>)` and says so, and its
`sync_type` is unchanged (a declared crossing with no synchronizer
still reports `none`). A waiver on the same crossing wins: the crossing
is then WAIVED and carries no `declaration` object. Divided/related,
gated, exclusive, reset, port-boundary and single-clock records are
never downgraded, and an already-INFO crossing is untouched.

- `id` -- the declaration entry's `id`
- `kind` -- `quasi-static`, `async-input`, or `protocol-assumed`
- optional `signal` -- the entry's source-signal glob, when given
- optional `crossing` -- the entry's `crossing` glob, when given
- optional `pattern` -- the entry's `pattern` glob, when given
- `reason` -- the entry's `reason`
- `owner` -- empty when not given
- `date` -- empty when not given
- `original_id` -- the crossing's id before downgrading (e.g.
  `VIOLATION-1`)
- `original_category` -- the category before downgrading (`VIOLATION`
  or `CAUTION`)

## `clock_phase` and `unused_clock_phases`

The per-crossing object and each entry in the always-present unused array
share the same fields. A [divided-clock declaration](../waiver-baselines.md#divided-clock-phase)
has `id`, `reason`, `owner` and `date` strings. Missing owner or date is
an empty string. Exact `source_domain`, `dest_domain`, `source_edge` and
`dest_edge` identify a directed clock pair. `offset_ps` is the designer's
signed 64-bit integer capture time minus launch time in picoseconds.
Readers must preserve integer precision. Zero is explicit. No modulo or
reverse-direction conversion is applied. An unmatched entry warns on stderr
and remains in file order in `unused_clock_phases`. A matching entry
retains its ID even if a separate waiver removes the CAUTION from the count.

## `unused_declarations[*]`

Signal declaration entries that matched no eligible asynchronous
VIOLATION/CAUTION in this run (also warned about on stderr) --
including an entry whose signal is already synchronized (INFO) or only
crosses divided clocks. Every entry that matches an eligible crossing
counts as used, even when an earlier declaration already downgraded it
or a waiver handled it.

- `declaration_id`
- `kind`
- `signal` -- empty when the entry used another selector
- `crossing` -- empty when the entry used another selector
- `pattern` -- empty when the entry used another selector
- `reason`
- `owner`
- `date`

### Recognized `sync_type` values
- `none` -- no synchronizer recognized
- `two_ff` -- flop-chain synchronizer of exactly 2 counted stages (see
  `sync_stages`)
- `three_ff` -- flop-chain synchronizer of exactly 3 counted stages
- `n_ff` -- flop-chain synchronizer of 4 or more counted stages (also a
  self-shift-register synchronizer of that width); `sync_stages` gives N
- `sync_cell` -- the destination is inside an instance of a registered
  synchronizer cell (`--sync-cell`, cdc-config `sync_cells`, or a built-in
  name) below the top, and no flop chain is recognized inside it. A cell
  whose flops form a visible chain is reported as `two_ff` / `three_ff` /
  `n_ff` instead, with `sync_stages`, and is gated by `--sync-stages`
- `gray_code` -- three or more bits of one Gray-coded register, each
  crossing on its own flop chain into the same domain. The source
  register must load an encoding of a unit-step binary counter in its
  domain. The verifier recognizes `b ^ (b >> 1)` directly or through
  one continuous assignment. It also checks supported pure functions
  and concatenations (for example, `{b[MSB], ^b}`) for widths of 2 to
  12 bits by evaluating every input. Each transition, including wrap,
  must change at most one bit. A one-bit toggle can serve as a pointer
  in a depth-1 FIFO.
  The counter increments by one or by a one-bit enable. The encoder may
  use the counter or its next value. Both registers must update under
  equivalent conditions, including identical enables in separate
  `always_ff` blocks, and share an asynchronous reset root and effective
  polarity. The encoder's reset value must encode the counter's reset
  value. For a nonstandard encoding, the counter must reset to zero.
  An early wrap, mismatched enables, or an unproven encoding leaves
  the ordinary bus checks in effect, regardless of signal names.
  A proven Gray bus synchronized as a single bus keeps its flop-chain
  `sync_type` and does not trigger `Ac_cdc04`
- `johnson_counter` -- a synchronized crossing (bit by bit or as one bus)
  from a Johnson (twisted-ring) counter: a register whose every write shifts
  it one place and feeds the bit shifted out back in inverted
  (`q <= {q[N-2:0], ~q[N-1]}` or `q <= {~q[0], q[N-1:1]}`, possibly under an
  enable), and whose asynchronous reset loads a Johnson state (`0..01..1`
  or `1..10..0`). One bit changes per clock, so the crossing is INFO and not
  an `Ac_cdc03` / `Ac_cdc04` finding. A binary counter, a ring without an
  asynchronous reset, a synchronous reset, load or clear, or a ring built
  from separate flops is not recognized
- `mux_sync` -- data captured under a synchronized enable: an
  unsynchronized crossing where every load of the destination flop (a write
  of a value other than the flop itself or a constant) happens only while a
  stage at least `--sync-stages` deep (never the first) of a recognized
  synchronizer chain, carrying a signal from the data's own source domain,
  is 1, or on an edge of it
  (`s != t` or `s ^ t`, t the stage after s). That stage must be the
  condition of an `if` whose true branch holds the load, or the select of a
  `q <= c ? a : q` hold, or one side of `&&` / `&` in it; an `else`
  branch, a `case` item, `||` or `!` does not qualify. Every other signal
  the load conditions read must be a settled flop of the destination domain
  (the flop's own asynchronous reset aside), found by its declaration: a
  net, a port, a flop of another domain, a crossing's capture flop, a first
  sample of a top input or a synchronizer stage before `--sync-stages`
  keeps the VIOLATION. svlens does not
  check that the protocol holds the data stable until the enable is seen.
  The crossing is INFO with no `sync_stages` and is not counted for
  `Ac_cdc03` reconvergence; the enable's own crossing carries the stage
  requirement, so with `--sync-stages 3` a 2-stage enable qualifies no data. A flop chain whose capture flop also reads the source of
  another synchronized crossing into the same domain is labeled `mux_sync`
  too
- `pulse_sync` -- a registered consumer of two chain taps suggests a
  pulse detector. A separate `Ac_cdc14` CAUTION keeps the counted chain
  when a plain one-bit source samples an input and the synchronized
  level and a delayed copy feed an XOR on the same output lane or the
  same receiving register. Verify event spacing, pulse width and whether
  both transitions are intended. A short pulse may be missed, and a
  long level may produce two events. No signal name determines intent.
- `handshake` -- single-bit req/ack chains crossing in opposite directions.
  The ack responds to the synchronized request, or both registered endpoints
  belong to the same `prim_sync_reqack` instance. Protocol timing is unverified.
  A plain asynchronous `Ac_cdc01` VIOLATION traced from the request's launch
  domain into that instance's destination FSM/ack flop (`dst_fsm_cs` /
  `dst_ack_q`), when both the req and ack crossings are recognized
  handshakes, is also `handshake` INFO: the destination side sees only the
  synchronized request and the caller's ack, so the trace is the protocol's
  held-data/control path rather than an independent crossing. A source from
  a third domain, a source inside the primitive, a same-named module without
  the recognized handshake pair, and related-clock CAUTIONs keep their
  verdicts; whether the caller holds the data stable and asserts ack only
  while the synchronized request is active is not checked.
- `async_fifo` -- a `gray_code` crossing whose register name contains
  `ptr`, `addr` or `fifo` (a FIFO pointer), or the storage data path
  of a recognized async-FIFO structure (see `fifo_structure`).
  For a recognized FIFO with non-power-of-two unpacked storage depth,
  otherwise informational synchronized pointer chains receive an
  `Ac_cdc07` CAUTION to check address bounds and wrap logic.
- `multirail` -- a wide-bus `Ac_cdc04` CAUTION whose source is the
  `prim_flop` inside a `prim_lc_sender` and whose capture flop is the
  `prim_flop` inside `prim_flop_2sync` inside a `prim_lc_sync`, at the
  same width of at least 2, on a counted flop chain: the OpenTitan
  life-cycle multirail transfer, where per-bit skew at the
  synchronizer output can only produce transient values that are
  neither the On nor the Off encoding. It is INFO and keeps
  `sync_stages`, so `--sync-stages` still gates the chain. A same-named
  sender or receiver without that internal structure, a width
  mismatch, and every unsynchronized capture of the sender output
  (direct, through a combinational decode, or through a `prim_lc_sync`
  with its flops parameterized out) keep their verdicts; the encoding
  values, the quasi-static sender, and the fail-safe receiver decode
  are not checked
- `diff_pair` -- a wide-bus `Ac_cdc04` CAUTION on one leg of an alert
  differential pair whose source is the 2-bit `prim_generic_flop`
  inside a `prim_alert_sender` or `prim_alert_receiver` and whose
  capture flop is the `prim_flop` inside `prim_flop_2sync` inside
  `prim_diff_decode` inside the opposite primitive, with the sibling
  leg captured by the same decoder instance, on a counted flop chain:
  the OpenTitan alert differential transfer, where both legs flip
  together and the decoder's skew FSM tolerates them resolving one
  cycle apart. It is INFO and keeps `sync_stages`, so `--sync-stages`
  still gates the chain. A same-named sender without the internal
  `prim_generic_flop`, a plain split capture with no
  `prim_diff_decode`, a single leg reaching the decoder, logic in
  front of a leg, and every unsynchronized capture keep their
  verdicts; the encoding values, the leg skew bound, and the
  handshake protocol are not checked

## Versions
- `1.6` adds `divided_clock_pairs`, `unused_clock_phases`, per-crossing
  edge, phase and timing review fields, and independent MCP references.
  A zero hold exception now appears as 0. The existing CDC gates are unchanged.
- `1.5` adds the optional `fifo_review` array on storage crossings.
  Existing keys and severity thresholds are unchanged.
- `1.4`, first written by svlens builds after the 0.5.3 release. Differs
  from `1.3` by the optional `declaration` crossing key and the
  `unused_declarations` top-level key; every `1.3` key keeps its
  meaning, so a `1.3` reader can ignore the new keys. Open asynchronous
  recommendations also gain conditional `--declare` guidance text.
- `1.3`, first written by svlens builds after the 0.5.3 release. Differs
  from `1.2` by the `fifo_structure` crossing key; every `1.2` key
  keeps its meaning, so a `1.2` reader can ignore the new key.
- `1.2`, first written by svlens builds after the 0.5.3 release. Differs
  from `1.1` by the four `sdc_multicycle_*` crossing keys; every `1.1`
  key keeps its meaning, so a `1.1` reader can ignore the new keys.
- `1.1`, first written by svlens builds after the 0.5.3 release (their
  `tool_version` can still say `0.5.3`). Differs from `1.0` by the
  `source_groups` key; every `1.0` key keeps its meaning, so a `1.0`
  reader can ignore the new key.
- `1.0`, first written by svlens 0.4.0. Reports from earlier svlens
  versions have no `version` or `tool_version`.

## Out of scope for Phase 1B freeze
- confidence levels
- unsupported construct summaries
