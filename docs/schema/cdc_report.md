# cdc_report.json schema contract (stable-now)

This document records the **stable-now** Phase 1B contract.
Additional confidence / rationale fields remain provisional until CDC analytical-trust
milestones freeze them.

`svlens cdc --format json` (or `all`) writes this file. svlens cdc analyzes
only the design hierarchy under `--top`; flops, clocks and crossings of other
modules in the sources are not reported.

CDC classifies registers by clock and reset, follows data and control
dependencies between them, and checks the clock relationship at each
crossing. The default pass inspects synchronizer structure and checks
data-hold and FIFO protocols on eligible paths. A data-hold result of
`conditional` identifies a replayable failure under the reported startup
conditions. A result of `unproven` leaves stability open. `--extended-checks` adds structural
clock, reset and setup rules. The port graph used by
[`conn --trace`](../cli-help.md#--trace) can show a path through several
registers without identifying the clock boundary.

Use `--network-json` to write [cdc_network.json](cdc_network.md) alongside
the report. It carries the same register graph and bit mappings as the
HTML viewer for debugging and independent pin comparisons.

## Top-level keys
- `version` -- report format version, `"1.8"` (see [Versions](#versions))
- `tool_version` -- svlens version that wrote the report, e.g. `"0.4.0"`
- `summary`
- `data_hold_summary` (when any row has a check or a direct capture)
- `clock_case_analysis` (for an accepted fixed SDC or SGDC mode) maps exact
  elaborated port, pin or internal signal paths to assumed levels 0 or 1.
  Clock relationships
  apply while these levels hold. Switching between modes is unchecked.
- `sgdc_reset_declarations` (when present) maps reset paths to the
  requested `active` level (0 or 1) and `synchronous` flag. This retains
  the model even for direct captures with no `hold_check`. It includes
  unmatched declarations. Use `reset_usage` for observed reset pins and
  check setup diagnostics before relying on a mode.
- `sgdc_port_clocks` (when bound with `--extended-checks`) maps each
  whole top port path to its physical clock input name. For example,
  `{"top.allow": "dst"}` assigns an external launch clock to an input.
  An output binding names the external capture clock. A binding can still
  have a `Setup_port` diagnostic if no internal receiver or driver was traced.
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
  asynchronous VIOLATION/CAUTION and no SGDC auxiliary bit in a data-hold
  review (always present, `[]` when none)

## `summary`
- `violations` -- crossings with category `VIOLATION`
- `cautions` -- crossings with category `CAUTION`
- `conventions` -- crossings with category `CONVENTION`
- `info` -- crossings with category `INFO`
- `waived` -- crossings with category `WAIVED`

The exit code is `violations` (plus `cautions` with `--strict`), capped at
254; see [`cli-help.md`](../cli-help.md#exit-codes).

## `data_hold_summary`

Counts crossing rows, including INFO and waived rows. These counts say
nothing about unreported register pairs. They do not change the exit code.

- `checked` is the number of rows with `hold_check`. It is the sum of
  `proven`, `violated`, `conditional` and `unproven`.
- `direct_without_check` counts rows with `direct_capture` and no
  `hold_check`. A direct capture with a diagnostic counts only under
  `checked`.
- `proof_kinds` splits `proven` by the property established. Missing
  kinds have count zero. Use `proof_kinds.capture_interval` when
  counting proofs over an actual capture interval. Keep mode, reset
  and path exclusions separate. This is not a transfer coverage ratio.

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
  JSON preserves the numeric precision used to compare periods and edges.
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
  vector bit feeding a scalar reset port. Fixed, in-range `[i]`, `[i:i]`,
  `[i +: 1]` and `[i -: 1]` select the same clock or reset bit.
  A distinct FF driving that indexed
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
- `task_limit` (only on `Setup_task`) identifies a call to a
  task or void function, or to a function whose value is dropped, that
  could not be expanded, or whose argument
  calls a function that writes a register and could not be expanded. It
  also marks two effects outside such a call: a function that writes a
  signal and gives a value, and a read of a static local. See the end of
  this entry.
  For `kind: "argument_order"`, `signal` names
  the shared state that one argument writes and another reads or writes.
  `dest` names that signal and `dest_*` locates a write in the function.
  The analysis cannot choose a unique sampling order.
  For `kind: "local_value"`, `signal` and `dest` identify the local whose
  required bits do not all have a known prior assignment. The destination
  location points to the read or to an update that implicitly keeps the
  previous value on its untaken branch. In a static task or function that
  value comes from an earlier call, so the local behaves as a register.
  For `kind: "write_value"`, `signal` and `dest` name the task input,
  local or register whose value could not be resolved. The destination
  location points to the expression supplying that value.
  When a function with a loop or indexed write fails to expand, the
  crossing can also have a `task_context` object. Its `target_kind` is
  `argument`, `local` or `register`. An `indexed_write` cause points to
  the address expression. Check the selected bits, prior value and any
  side effects. Loop causes identify the operation that failed
  (`loop_header`, `loop_initial`, `loop_condition`, `loop_step` or
  `loop_body`). A `function_body` cause points to the containing function
  when analysis stopped without isolating one operation.
  Optional `file`, `line` and `column` fields locate that cause separately
  from the task call and the expression that consumes the result.
  For `kind: "unsupported"`, the destination location points to the last
  statement that the expansion entered, to the declaration of a routine
  that svlens does not enter, or to the argument if only its
  function could not be expanded. It has neither `signal` nor
  `limit`, and `--deep-tasks` does not help. The missing construct can
  be in that statement or in a function that it calls.
  These signal-based notices omit `limit`. Budget failures include a numeric `limit` and one
  of the kinds below. `--deep-tasks` increases all five limits for each
  expansion. The report gives the limit that actually stopped the call.

  | Kind | Default | With `--deep-tasks` | Counted work |
  |---|---:|---:|---|
  | `call_depth` | 8 | 16 | Nested task calls |
  | `forwarding` | 128 | 512 | Pure forwarding calls |
  | `statements` | 128 | 512 | Statements including blocks |
  | `expression_depth` | 8 | 32 | Expression nesting |
  | `expressions` | 16,384 | 524,288 | Expression visits including substituted locals |

  `source` names the outer task, and `source_file`, `source_line` and
  `source_column` identify its call. The corresponding `dest_*` location
  points to the statement or expression where expansion stopped. These
  locations are available when the compiler can map them to source.
  The INFO row appears in both modes because the register writes and FF
  paths for the call can be missing. It does not increase the exit count.
  Absence of this row only rules out these particular stopping conditions.
  A call written in an `initial` or `final` block has no row, because
  svlens finds no FF in these blocks. A call inside the routine that such
  a block calls can still have one.
  An `unsupported` row also marks a function that writes a signal or an
  output argument when its value is used outside a call statement, for
  example by a nonblocking assignment, an `if` or `case` condition, a
  loop bound or `$display`. A blocking assignment that svlens expands has
  no row. The rows of the value itself are still reported, except for a
  function of a virtual interface, or one of a package or class that reads
  a signal by its path: svlens does not follow these reads, and the row
  marks them, too, also below a call that svlens expands.
  A `local_value` row also marks a read of a static local or argument by
  its hierarchical name from outside its routine, directly or in a
  function that gives a value. In both cases `source` names the routine
  that has the effect, and both locations point to the call or the read.
  A value that a block only gives to an assertion or a system task has no
  row, nor has a branch of the block that a constant turns off. Inside a
  called routine both count, so its row can appear although nothing is
  missing. A `$cast` or another system call with an output argument has a
  row only when its value is used, because the output is analyzed when the
  call is the whole statement. `source` is then the name of the system
  call, or that of the called routine if the call is one of its arguments.
  A method that writes a signal has a row, but not a statement that only
  calls one to read signals or change its object, nor a method that a
  derived class overrides if that of the declared class writes nothing.
  A `checker` row marks a checker instance, named by `source`, that drives
  a signal outside of it. svlens does not analyze checkers.
  An unsupported task that writes only its output arguments has no row,
  because those are analyzed at the call, unless a function in its
  arguments writes a signal or it has one of the reads above.
- `trace_issues` (only on `Setup_trace` with `--extended-checks`) lists
  the causes shared by every endpoint in `path`. Each item has a `kind`.
  `feedback` means the walk revisited an active signal. This alone cannot
  establish a physical combinational loop. `origin_limit` and
  `traversal_limit` add the integer `limit` for projected routes and
  expanded signals, respectively. A report can contain multiple groups.
  The projected route limit is measured in 4,096 full origin slots per
  projection. If this alone cuts a register assignment, a second walk
  can store multiple control slices per slot, retaining individual ranges
  and RTL paths. Only a complete retry replaces the original sample. This
  budget does not limit the total memory of the analysis.

  For a masked memory write loop, the cause and integer `limit` can
  also identify a bound on candidate rows per select (`storage_row_limit`,
  256), loop iterations (`storage_iteration_limit`, 256), index expressions
  across iterations (`storage_binding_limit`, 4,096), or candidate rows
  accumulated across iterations (`storage_projection_limit`, 4,096).
  A uniform write to a deep memory can store one repeating column
  range instead of enumerating its rows. Such a range costs one
  projection. See [repeated memory columns](cdc_network.md#repeated-memory-columns).
  Exceeding one of the applicable bounds discards the whole expansion. The remaining
  write dependencies can include unrelated columns. Inspect the address,
  mask and part select at the reported write.
  These rows describe coverage and make no CDC safety claim.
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
nested inside one, through a module-level assign and through an input port of
a child instance; only the bits the reading scope writes come from its own
flop. Before v0.4.0 a loop entry was `genblk<slot>`, shared by every loop.

The name ends with the field and the constant indices that the block writes:
`v.hi`, `v[1]`, `v[7:4]`, `v[1][0]`, `v[1].valid`. It is the name alone when the
block writes all of a vector or a one-dimensional array, also one element at a
time. A generate scope leaves out the last indices of a variable from outside,
as for `q[i]` above. An index that a signal or a loop gives is left out too:
`v[1]` for `v[1][n]`. If several blocks of a scope write one array by such an
index, each name has the address (`mem[wr_addr]`), or a number if another block
uses the same address or the address is an expression (`mem[*]#1`). The other
writes of that block, such as a reset of `mem[0]`, belong to the same flop.
A struct or a slice that is reset as a whole (`st <= '0;`, `s[1:0] <= '0;`) and
loaded by field or bit has a flop for each of them, such as `st.valid` or `s[0]`;
`st` is only the source of fields that nothing loads. Reports before version 1.7
had `st` as the source of all of them, more rows for `s[1:0]`, `v[0]` for
`v[1][0]` and `v.valid` for `v[1].valid` in unpacked arrays, and `mem` for both
ports of a memory if one of them also clears an entry. A waiver for such a flop
needs the new path.

For an indexed packed record such as `banks[i].pages[j].enable`, the graph
keeps the selected field and records both index inputs as controls. It
projects up to 256 possible rows in total across dynamic dimensions.
Beyond that budget the remaining selection can include unrelated fields.
A guard reaching adjacent output words can share an interval when the
source bits, role and logic path match. Holes between writes stay separate.

A register that a block writes by a path, such as a member of an interface, has
the path of its declaration, `top.bus.valid`, in whatever scope the block is. If
blocks in different generate scopes write one array by a signal or a loop, their
registers share one path. No synchronizer is matched to such a path, so a
crossing from or into it stays a VIOLATION. If a modport port stands for an
expression (`modport tx(output .valid(data[1]))`), a register written through it
has the path of that port: `top.bus.tx.valid`.

- `source_domain`
- `dest_domain`
- `source_root_domain`, `dest_root_domain` -- top-level clock provenance when
  established through direct aliases or recognized single-input clock
  gates/dividers; empty when unresolved or ambiguous. Equal root labels do
  not imply the local domains are synchronous or safe to cross.
  A structural `gated` classification requires matching edges and a unique
  path from both clock pins to one origin through aliases, ports and at least
  one low-latched AND gate. The enable latch must open while that same clock
  is low (`!clk`, `~clk` or `clk == 1'b0`), in an `always_latch` or in an
  `always` block without an edge. A `prim_clock_div` output or explicit
  generated-clock target starts a new branch. An unrecognized driver, mux,
  inversion or conflicting drive blocks this inference. Explicit asynchronous
  groups take precedence.
  These paths remain visible as low-severity `INFO` unless `--ignore-gated`
  removes them. They do not contribute to asynchronous fanout or require a
  synchronizer. Gate timing and transfer stability are unverified.
- `capture_conditions` -- signals in conditions guarding assignments to the
  destination FF. This is a review inventory, not proof that the enable is
  synchronized or that source data is stable when captured. A conditional
  wide-bus async crossing can carry an `Ac_cdc08` recommendation while
  remaining a `VIOLATION`.
- `path` -- the signals through which the assignment of the destination
  reads the source: the source itself or, for example, a wire. For shared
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
- Optional `capture_selector` identifies a control FF that prevents
  counting an otherwise matching scalar data chain. Its `signal`,
  `clock` and `edge` describe the selector's driver. The receiver uses
  `receiver_clock` and `receiver_edge`. The `reason` is `domain` for
  different capture domains, `edge` for opposite sampling edges,
  `period` for different period declarations or `waveform` for different
  SGDC waveforms. A unique write can supply `driver_file`, `driver_line`
  and `driver_column`. This gives one counterexample to the clock match.
  The selector may also have its own crossing. When a guard combines
  multiple inputs, the reported driver can be upstream of the wire
  in `capture_conditions`. Follow the control route to see that input.
  A driver is ruled out only when the resolved clock, clock gate and D
  logic block each of its uses, even if those uses settle at different
  times. Each driver is tested alone, so a hazard that needs two of them
  to switch together is not covered. An asynchronous set or reset is
  inactive in this check and has its own finding. An event that loads
  other data counts as a clock. This check leaves SGDC case inputs free so a mode-specific tie
  cannot silently remove a structural conflict. A `quasi_static` control
  is still reported here. A clock mismatch alone does not establish
  a timing failure.
- Optional `blocking_read` explains why the intermediate `signal` does
  not add an earlier sample. A blocking write or task output copy reaches
  the destination's nonblocking read on the same edge. The read uses
  the updated value. The write itself may depend on an older value.
  The object can include `write_file`, `write_line`,
  `write_column` and the corresponding `read_*` fields. A task points to
  its actual output argument. These locations identify the data write and
  its use. An opposite arm may write a constant. The network shows the
  intermediate signal as a `blocking` step. It adds no FF to the graph.
  The field is omitted when the reaching data write is ambiguous or the
  destination has several writes. Its absence says nothing about the
  number of stages.
- Optional `stage_read` identifies one downstream FF (`reader`) when a
  single launch reaches a mixed, packed first stage. `first_offset` is
  relative to the destination FF of the crossing. `reader_offset` is
  relative to the downstream FF. Both count from the least significant bit.
  - `kind: copy` means the reader bit copies the first-stage bit
    unconditionally. An optional `other_reader_offset` shows a second D
    input fed by that same bit, which can expose first-stage fanout.
  - `kind: shared` gives an `other_first_offset` feeding the same D input.
    The graph shows competing inputs and the verifier found no
    unconditional second-stage copy. This is structural evidence.
  - This object describes one example. Use `rule`, `category` and
    `sync_type` for the crossing verdict. The field can be absent even
    when other stages exist.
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
  is the capture flop alone (an `if` enable or a `case` selector aside) or a
  word in which each bit copies a flop (`q <= {n, m}`). It
  forms the recognized pair with the capture flop and need not be a plain
  copy: it may be enabled, written in `case` items, or read only part of the
  capture flop. For a scalar second stage that explicitly reads its own Q,
  svlens checks the final next-state expression. Outside a recognized reset,
  only other registers on the destination clock may select between the
  first stage and the unchanged second stage. The `rationale` names both FFs.
  An enabled copy gives no guarantee that every source pulse is sampled.
  The same holds for a capture flop (`s <= en ? d : s`). With an enable from a
  port or another clock, or a reset inside the `?:`, it stays a VIOLATION.
  Any other reader of the capture flop makes the crossing an
  `Ac_cdc05` VIOLATION: a flop, logic, an event control or its `iff` condition,
  a clock gate, a gate primitive, or an `output` or `inout` port. So do two bits
  of stage 2 that load the same bit of it. If svlens cannot tell, as when a task
  writes stage 2, the `recommendation` says so, and the crossing is a CAUTION
  with `Ac_cdc05` or the rule that it has anyway.
  Each further stage (3 and up) is a
  flop on the destination clock, fed directly by the previous stage at the
  same width, with no other reader of the previous stage, that is a plain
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
  as the capture flop counts the elements that the value passes, and only when
  nothing but the last of them is read; the flop after it may then be one
  element wide. An array with one such register per bit
  (`q[i] <= {q[i][N-2:0], d[i]}`) and a flat vector that shifts whole words
  (`q <= {q[W-1:0], d}` with `2*W` bits) count the same way, also when the next
  value has a name of its own (`q <= q_d`). The flop after such an array or flat
  vector counts only if a net or a port carries the last word to it. A deserializer
  read in parallel or an enabled shift counts 2 when the pair qualifies. So does a
  shift register of single bits or packed words that is itself a port; one of the
  other kinds that is a port is a VIOLATION. If anything but the second element
  reads the first one, the crossing is an `Ac_cdc05` VIOLATION. Behind a capture flop
  (`m <= d; q <= {q[N-2:0], m};`) a shift register adds N stages, or one if it has
  an enable or if anything reads an element before the last.
  Several flops may read the last element of an enabled shift, unless the enable
  reads an earlier element. An enable from another clock is a VIOLATION of its
  own. XOR/LFSR feedback does not qualify as a direct shift. From stage 3 on, an enabled flop,
  an observer flop on one bit of the synchronized value, and an edge detector's
  delay flop are not stages. The [option](../cli-help.md#--sync-stages) has more
  details. `--sync-stages N` compares against this count. Present only when a
  chain was counted; absent for `none`, `sync_cell` and `mux_sync` except that
  extended `Reset_release` reports can record the release stage count with
  `sync_type: none`. `sync_type` and `sync_stages` always agree for flop chains,
  including the `Ac_cdc12` quasi-static hint record.
- `rule` -- the rule id (`Ac_cdc01` ... `Ac_cdc15`, a convention rule or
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
  not verify Gray constraints or FIFO protocol. `hold_check` covers the hold
  interval of a payload that is captured under a condition.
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
  `inferred_asynchronous`). A chain of single-bit inverters and direct
  aliases back to a unique scalar clock input preserves edge polarity.
  For example, `posedge n` where `n = ~clk` samples on `negedge clk`.
  Opposite-edge transfers remain visible as `same_source` timing
  cautions even with `--ignore-gated`. A live clock mux, latch, gate,
  ambiguous driver or separately declared intermediate clock stops
  this inference. `divided` is declared (SDC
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
- `dynamic_phase` is optional evidence on an unsynchronized `Ac_cdc01`
  VIOLATION. Both clock paths reach the same scalar input or declared
  primary clock, and live logic can select between polarities.
  Nested muxes must trace to that root on every active branch.
  For an XOR or XNOR, exactly one operand must trace to a declared
  primary clock. The other must pass the same checks as a mux selector.
  Primitive gates can have two live pins after known levels are folded.
  An input driving another clock through a direct or inverted alias
  cannot serve as the selector. A live phase choice never joins domains.
  `root` is the elaborated input path. The booleans `source_select` and
  `dest_select` identify which paths contain phase selection. The local
  domain edges do not imply a fixed sampling edge at that root.
  `steady_edges` compares the nominal root edges while controls are
  stable and gates pass the clock. It accounts for falling-edge FFs
  and inversions on both paths. A bounded Boolean comparison can match
  equivalent or complementary controls written in different forms,
  such as an XOR and a sum of products. A match yields `same_edge` or
  `opposite_edge`. Otherwise the value
  is `unresolved`, which includes mode-dependent relationships.
  Optional `source_controls` and `dest_controls` list the bits that can
  change each clock's polarity in the selected mode. Each entry has a
  hierarchical `signal` and a `kind` of `input` or `register`. A register
  also has `clock_root` when its active edge traces to a single input bit.
  The Boolean check treats input and register values as independent.
  Fixed pins apply locally. Cancelled terms and gate enables that only
  stop the clock are excluded. A list is omitted for a fixed phase,
  more than 32 control bits or an inconclusive dependency check.
  Missing lists do not establish stability.
  Unknown selector drivers or a second clock in the select logic
  can prevent evidence from being emitted.
  The checker retains `relationship: asynchronous` and all CDC checks.
  The trace can follow a low-latched AND gate back to its clock
  input. Check enable timing separately. The evidence does not prove
  that both modes are reachable or that switching is glitch-free. It does not assert a generated clock.
- `clock_phase` is present only on a matching divided CAUTION, including
  one subsequently waived. See [phase fields](#clock_phase-and-unused_clock_phases).
- `timing_review` is an optional list of checks for STA review. The
  following codes have no effect on severity, classification or gating.
  * `dynamic_phase` calls for checking extra sampling edges while
    switching modes and data stability on the receiving edge.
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
- optional `direct_capture` -- true when all receiving bits that read a
  source copy one of its bits on each passing clock edge with asynchronous
  controls inactive. The original CDC finding remains. This describes the
  data input only. It establishes neither safe clock gating nor payload
  stability. A single asynchronous reset can clear or set each lane.
  The test uses the source polarity with that reset inactive. A load
  enable, an unrelated OR input or an inverted data lane is not a copy.
  Clock gates remain load enables and retain their `hold_check`.
  With declared resets the default report keeps independently established
  sender invariants even for unconditional copies.
- optional `hold_check` -- whether the source keeps a payload unchanged while
  the other domain captures it; see [Data-hold](#data-hold). Present on
  every `mux_sync` crossing, but not on the `Ac_cdc12` hint that repeats one.
  Also on an `Ac_cdc01` or `Ac_cdc05` VIOLATION, and on an `Ac_cdc04` CAUTION
  where another flop copies the capture, unless the destination loads the data
  at every edge of its clock or has a path that names several flops. A search
  that stops before it can tell such a load leaves the key as `unproven`.
  [Direct capture diagnostics](#direct-capture-data-hold) can add the
  otherwise omitted check for an exact destination.
  When an `Ac_cdc04` single-bit reader samples a wider word every edge and
  an SGDC mode triggers a source invariant check, both successful and
  unresolved checks remain visible. The structural caution stays in place. Keys:
  * `status` -- `proven`, `violated`, `conditional` or `unproven`
  * A proven row carries a machine-readable `proof_kind` and a short
    display string `proof_label`. Earlier reports can omit both.
    * `capture_interval` means the payload cannot change between the
      last receiving clock edge before capture and the capture.
      Check the recorded assumptions and control synchronization.
    * `path_exclusion` identifies a path excluded by the current model.
    * `lane_invariant` applies only to `invariant_bits`.
    * `mode_masked`, `reset_masked`, `reset_held`, `receiver_invariant`,
      `reset_invariant`, `source_invariant`, `completion_invariant` and
      `settled_invariant` correspond to the flags described below.
    * Treat `unspecified` and any unrecognized value as an unknown
      proof scope. The synchronization type alone cannot establish it.
  * Optional `path_exclusion` qualifies `proven`. No enabled transfer
    remains for this pair in the model. Keep the structural graph for
    debugging. Exclude these rows when counting timed data-hold proofs.
    * `control_simplified` means all mapped lanes are controls and the
      binary model removes their path to the receiving D input.
    * `no_bit_path` means there is no bit path after simplification.
      Check the source and destination slices and constant inputs.
    * `guard_blocked` means the model blocks every path at this edge,
      even with separately arriving payload copies.
    Check mode assumptions and recheck the synthesized implementation.
    None of these results establishes physical timing or glitch freedom.
  * Optional `copy_lanes` gives partial structural evidence for an
    unresolved check with at most 256 receiver bits. Indexing the source
    costs one step per bit within the 16,384-step diagnostic limit. Append
    `source_select` and `dest_select` to the reported endpoints.
    An empty selector denotes a scalar. `guarded` means the normal
    data arm is paired with destination feedback in a mux. Otherwise
    the normal input copies the source directly. This field ignores
    clock gating and describes operation with asynchronous reset
    inactive. It does not establish an enabled capture, payload
    stability or the absence of paths on any unlisted bits.
  * `async_control_cut: true` -- the sender reaches a compound asynchronous
    control. With all other FF outputs fixed, cutting that control removes
    every route from the sender into the receiver update logic. The sender
    has no independent clock or gate route in this one-edge model. This
    includes asynchronous load data in the update check. Between edges,
    the control can change other FFs, including clock selectors. The data-hold
    stays `unproven` and the structural warning remains. Analyze reset
    assertion, release and sampling timing separately.
  * `reason` -- how the payload can change, that it cannot or does not reach
    the destination, or what stopped the search. It names a payload by its
    variable, with the indices that all of the checked bits share
  * `assumptions` -- conditions of the proof or counterexample, such as a
    reset that stays inactive during operation. SGDC scalar mode levels
    also apply to paths eliminated during graph construction. A grouped
    prerequisite can list multiple `quasi_static` registers.
  * `source_invariant: true` -- the temporal search was inconclusive,
    but every modeled source bit feeds back unchanged for all initial
    values and its asynchronous controls are inactive in this fixed mode.
    The data-hold status is `proven` only within the interval. The path remains,
    with the original structural category and synchronizer classification.
    Check entry, exit and absolute timing separately. An endpoint marked
    `quasi_static` alone cannot supply this proof.
  * `receiver_invariant: true` means every destination bit keeps a
    constant value for arbitrary transmitter activity under the stated
    conditions. A receiver with inactive reset can hold any earlier value
    by feedback. A constant asynchronous load can instead hold the receiver
    in reset or establish the base value for induction after release.
    See `reason` and `assumptions` for the interval. An asynchronous
    enable or clock can still toggle. Keep the structural warning and
    check other modes, reset release and metastability separately.
  * `invariant_bits` lists the selected sender bits when a source or
    reset invariant covers only the lanes reaching this receiver.
    Other lanes can change. Both whole-word flags are omitted in this
    case. Names use RTL selects relative to the top.
    A sender-dependent clock or asynchronous control prevents this proof.
    An input pipeline can change during startup if its consumer retains
    the reset value at every step. The checker advances registers together
    only when their clocks, gates and asynchronous resets agree before and
    after mode selection. It follows up to eight edges, then allows both
    values for each bit that keeps changing. A proof requires a state that
    covers every later transition within eight more iterations. Reaching
    the iteration limit alone cannot prove a lane invariant.
  * `settled_data_independent: true` accompanies an `unproven` check when
    no capture is reachable and a separate binary support check excludes
    the entire sender from every settled receiver D bit. The check holds
    other FF outputs and inputs fixed at arbitrary modeled values with
    the clock gate open. Revisit the listed mode assumptions and inspect
    arrival times at reconvergence. A transient can still reach D. The
    [serial controller cases](../../bench/cdc_structural/routes/fsm_influence/README.md)
    include such an example. This flag never waives a crossing.
  * An optional `arrival_probe` accompanies `settled_data_independent`.
    It describes a pulse in a reduced Boolean model with one FF output
    rising at different times at its direct loads. `trigger` names that
    bit and `dest_bit` identifies the receiving D input. The reported
    sender bit `source_bit` may be the trigger (`role: trigger`) or
    one of the `fixed_inputs` (`role: condition`). Each entry in
    `fixed_inputs` provides a `signal` and a binary `value`.
    In `expression`, all numbered copies such as `@1` start at zero.
    Set them to one in the indicated `order`, one at a time. `d` gives
    the initial D value followed by one digit after each change.
    For a condition, `flipped_d` repeats the order with only that bit
    inverted. For example `101` and `111` show a low pulse disappearing.
    The diagnostic tries up to four direct uses, seven other input bits
    and 32 nodes per cone. A missing probe does not establish glitch
    freedom. The expression describes the reduced graph. Synthesis can
    move or eliminate its loads. Inspect the netlist, reachable states,
    arrival delays and the sampling aperture separately. This evidence
    creates no data-hold violation, event trace or VCD. The
    [address cases](../../bench/cdc_structural/tasks/bindings/branch_effects/correlated/arrivals/README.md)
    compare the same experiment across synthesis stages.
  * `mode_masked: true` means an independent SGDC selection prevents
    this sender from affecting any modeled receiver data bit in the
    selected mode. Other inputs can still update the receiver. A mode
    on the sender or receiver itself cannot justify the exclusion.
    For an unpacked memory a disabled request can exclude the named
    write port or the receiving read port. This says nothing about
    writes from other ports. The structural warning remains visible.
  * `reset_masked: true` -- the sender can change, but other registers
    keep their reset values and block every modeled data path into this
    receiver. For a shared array the exclusion covers only the named
    write or read port. A single request must guard the complete clocked
    body and stay low by induction. Other ports may still change the
    storage. The mode must hold from reset release onward. The structural
    finding remains for other modes.
  * `reset_held: true` -- an asserted asynchronous control forces every
    sender bit to a constant value throughout the interval. The reset
    must have taken effect before the interval. Recheck operation after
    release. The structural finding remains.
  * `completion_invariant: true` means that the receiver can use the
    payload only after a two-stage completion signal has propagated.
    The sender can change before completion. The proof requires overlapping
    resets and the declared mode from release. It leaves structural
    warnings in place and makes no claim about eventual completion.
    The source controllers and payload must share the original clock
    and any gate. The checker enumerates up to six bits per controller
    including unused codes. Across coincident edges it allows each
    sampled bit to take its old or new value independently. A possible
    match must imply actual entry. Splitting up to four local control
    bits preserves mutually exclusive updates. A foreign or opaque
    sample stays unconstrained. The two-stage argument is disabled
    when the required synchronization depth exceeds two.
  * `settled_invariant: true` applies only after a second two-stage
    pipeline on the same clock and reset witnesses two completed edges.
    A configuration bit must stay high from reset release, and both
    pipelines must start at zero. The sender can change during startup.
    A coincident sample at the second edge is too early. The receiver
    may still change later. Structural warnings remain visible.
  * `reset_invariant: true` -- the sender starts at its declared asynchronous
    reset value and retains it on every source edge under the reported
    conditions. A control FF can supply a constant only after the checker
    establishes its reset value and proves it cannot change. This result
    requires an assertion before the interval and the stated mode from
    release onward. A joint proof requires the listed resets to overlap
    before the first release. An auxiliary register may instead stay
    in asynchronous reset. Its original constant load must already
    have taken effect before that release and persist throughout.
    Each released register must preserve its value on
    every independent clock edge. The checker verifies the asynchronous
    load in the original graph before applying operating mode levels.
    A single declared reset can establish several derived controls
    if its assertion forces every load in the original graph. In that
    case external mode pins must also hold during reset. Internal mode
    constraints cannot select the reset path until release.
    A projected controller proof enumerates the encodings of one
    two- to four-bit state register from reset. Untracked inputs can
    vary on every step. All controller bits sample one digital input
    valuation per clock edge. Check asynchronous fanout separately.
    A write before entering an idle mode can invalidate
    the conclusion. The original structural finding remains. Receiver
    synchronization, reset release and mode transitions need separate checks.
  * `initial_state_reachability` -- present only for `conditional`. Four
    string arrays describe the [startup sequence](#initial-state-reachability).
    `power_up` and `release_state` list register bits as `name=value` before
    assertion and at release. `reset_inputs` lists pins held during reset.
    `reset_edges` lists clock edges in order, including repetitions. A
    falling edge has the suffix ` falling`. Without reset both reset arrays
    are empty and the two states coincide.
  * `fanout_check` -- optional [Fanout Sensitivity](#fanout-sensitivity)
    evidence on an `unproven` result. Strings `source` and `stage` identify
    the request and first synchronizer flop. At `split_edge` (one-based
    index in this object's `trace`, excluding reset), `delayed_sampler`
    samples the previous first-stage bit (`old_value`) and `other_sampler`
    samples its complement. If either reader inverts its input, the Boolean
    fields `delayed_value` and `other_value` give the actual bits stored.
    Otherwise they default to `old_value` and its complement, respectively.
    Both sampler names are strings. `startup` has the four arrays described
    above. `assumptions` and `trace` are string arrays local to the experiment.
  * `dependency_check` identifies a possible late change in a transfer
    that the payload proof relies on. The payload remains `unproven`.
    The checker reports this object only when the dependency search
    isolates one source bit and one reader. `source` and `dest` are
    hierarchical register paths. Append `source_select` and `dest_select`
    respectively for the exact bits. A scalar select is an empty string.
    The nested search skips trace replay. Check the dependent crossing
    separately for a confirmed violation and trace.
  * `focused_retry` is present when `--data-hold-focus` actually ran
    an extra search for this transfer. `previous_budget` and `budget`
    count the steps allowed per attempt before and during the retry.
    `rows` counts the checks at this destination that shared the extra
    pass. An attempt may use fewer steps or stop on another limit.
  * `clock_replay` explains why a candidate from the free-clock search
    remains `unproven`. For `kind` equal to `internal_clock`, the search
    cannot establish when a generated or gated clock ticks. For
    `related_clocks`, two edges cannot be scheduled independently.
    For a single-bit receiver driven by a source FF and a selector FF
    on the opposite receiver edge, the search can retry a concrete
    sequence. Both drivers must sample free inputs on direct clocks.
    The retry primes both drivers, samples once, then updates the selector
    and source before the next sample. It checks the sequence from all
    allowed initial states and needs a depth of at least six. A failed
    retry leaves the transfer unproven. It cannot prove stability.
    `register` identifies a sampling FF, `clock` gives its named RTL event
    signal (empty for an unnamed expression), `event` gives the RTL
    `posedge` or `negedge`, and `edge` describes the effective edge after
    clock folding. A positive event on an inverted pin can therefore
    appear alongside a falling edge of its source. The second FF uses
    `related_register`, `related_clock`, `related_event` and `related_edge`
    when applicable.
    For `internal_clock`, `driver_register` identifies the unambiguous
    FF driving the effective edge. `driver_clock` and `driver_event`
    give that FF's own clock pin and active event when known. Follow
    this FF in the network to inspect its enable, reset and next value.
    `folded_gates` counts latch-based gates folded between the effective
    edge and the sampled pin. It is omitted when none were folded.
    This information does not establish a division ratio or a valid
    event schedule.
    `tracked_bits` counts the register bits under analysis and
    `candidate_rounds` counts search rounds for the candidate. Neither
    measures elapsed hardware cycles. There is no verified event trace
    or VCD for that attempt. Periodic attempts report this independently
    under `periodic`.
    An optional `blocker` distinguishes a parent timed against another
    participating clock (`related_parent`), an exhausted parent-edge budget
    (`parent_depth`) and a divider that reaches a fixed point
    (`stationary_driver`). An internal control that asserts again during
    replay gives `control_reasserted`. These last three include `failed_step`
    in the candidate order and cumulative `parent_edges` tried from reset.
    Increasing `--data-hold-depth` can help with `parent_depth`.
    Other blockers include additional internal clocks
    (`additional_clocks`), an internal asynchronous control of the divider
    (`internal_control`) and a primary input affecting its next value
    (`driver_input`). The blocker describes one obstacle. Removing it
    can expose others.
    `driver_inputs` lists up to 16 distinct bits found while inspecting
    the immediate driver. `signal` identifies the bit. For `parent_clock`
    and `other_clock`, `event` is the effective active edge. For
    `async_control`, `gate` and `next_state`, optional `register`,
    `clock` and `event` identify the driving FF and its sampling event.
    An asynchronous control may be a set or load as well as a reset.
    Repeated bits appear once, with the first applicable role. Self
    feedback is omitted. `driver_inputs_incomplete` flags a truncated
    list or a dependency the diagnostic could not resolve. The list
    excludes transitive fan-in. Use the register links to trace upstream.
  * `divider_replay` accompanies a free-clock violation when the checker
    reproduces each required edge using a separate reset-driven divider.
    `side` is `source` or `destination`. `generated_clock` and `generated_event`
    identify the effective register bit and edge, before `folded_gates`
    latch gates. `parent_clock` and `parent_event` identify the independent
    input clock and its active edge. `reset` and `reset_active` initialize
    the `state_bits` generator bits. The reset is then released.
    A divider held in reset by another register can also have `release`.
    Its `register` and `active` identify the internal asynchronous control
    and its asserted level. The control deasserts after the one-based
    `parent_edge` counted from primary reset release. All divider registers
    sample the old control on that edge. For a two-stage release and a
    rising toggle, release after edge 2 allows the first rise on edge 3.
    Each entry in `ticks` gives a one-based trace `step` and the number of
    additional `parent_edges` needed since the previous generated event
    or reset. For example a toggle starting at zero needs 1, 2 and 2
    rising parent edges for its first three rising events. The logical
    VCD records this per-step count as `parent_edges` and zero on unrelated
    steps. The parent may pause between events. Auxiliary input clocks
    may also tick independently when no effective root, sampled state or
    clock constraint ties their events to the parent. This replay establishes
    event order under that assumption. It makes no claim about fixed
    periods, phases or physical setup and hold times.
    `--data-hold-depth` limits the cumulative number of parent edges
    independently of its reachability-round limit.
  * `limit_advice` suggests the next check for a recorded search limit.
    A retry can reach a different limit, so this field describes the
    final resource stop when both limit objects are present. A larger
    budget cannot guarantee a verdict. Periodic limits and advice stay
    under `periodic`, separate from the original data-hold result.
  * `resource_limit` reports a hard limit on the main search or a startup
    replay. A main search stop takes priority. A local replay limit is
    reported only when no later candidate yields a witness. Its fields
    `kind`, `limit` and `phase` identify the resource and operation.
    `bdd_nodes` counts nodes in one decision diagram, including its terminal.
    `variables` counts variable levels in that diagram. `depth` counts
    reachability rounds including the initial target set. A depth stop
    leaves the data-hold check unresolved unless a separate check settles it.
    The [search options](../cli-help.md#data-hold-search-limits) control
    depth and per-diagram node limits independently. `budget`, `spent`
    and `tracked_bits` describe the attempt that hit this limit. If a
    larger retry reached a resource limit, the earlier `step_limit` stays
    visible alongside it. In this case `reason` gives the retry limit and
    phase first, then the earlier step budget. Neither limit is a verdict
    about the circuit.
    For the main temporal search, both limits report `peak_rings`. This is
    the largest number of reachability rounds built in that attempt,
    including the initial target set. Zero means no such set was built.
    Startup replay reports the depth of the stopped lane in this field.
    A refinement can restart from the first round. The count is neither
    the number of transitions checked nor a physical clock duration.
  * `step_limit` is present when the next operation would exceed a data-hold
    search's work budget. The initial pass divides 67,108,864 steps equally
    among eligible rows, up to 16,777,216 per row by default. The default retry has
    another 67,108,864 steps for unresolved conditional captures that hit
    the step limit. Gated copies can retry. Unconditional captures skip
    retries. When the full retry share is below the cap and half the pool
    gives each pending row a positive allowance at least twice its initial
    share, the checker uses two equal pools of 33,554,432 steps. Only rows
    still at the step limit share the second pool. Otherwise the checker
    uses one retry pool. `--data-hold-extra-steps N` allows one further
    pass with N steps shared equally among rows still at the step limit
    after the default passes. `--data-hold-focus` limits only this last
    pool to checks at the exact destination FF path. The eligible set is
    frozen before that pass.
    Rows already settled or stopped for another reason keep their results. Shares
    that would not increase the prior limit are skipped. `max_steps`
    gives the ceiling set by `--data-hold-max-steps` before sharing.
    Raising it leaves the size of the shared pools unchanged.
    `budget` counts steps allocated in the
    reported attempt. `spent` counts steps before the refused operation, and
    `requested` is the cost of that operation. It may exceed the remaining
    allowance even when `spent` is below `budget`. `tracked_bits` counts
    the register bits tracked at the stop. These counts do not measure
    clock cycles or FF path depth. Other state or model limits can leave
    the verdict unproven without this object.
    `phase` identifies the operation. `connectivity` finds data and control
    paths. `reset_candidate` tests unnamed asynchronous reset candidates
    and `reset` covers the rest of reset analysis. The remaining values are
    `capture`, `transition`, `reachability`, `refinement`, `witness` and
    `review` for follow-up transfer checks. `initial_state_reachability`
    covers the additional search for a startup-dependent failure.
    `completion` covers the bounded terminal-state proof when the
    original search has no earlier step limit to report. This probe
    gets a separate attempt with the same per-search cap.
    `fanout_sensitivity` covers the single-edge disagreement experiment.
  * `trace` -- for `violated` and `conditional`, the clock edges leading to
    a changed capture (see [Reading a trace](#reading-a-trace)). The trace
    starts at release for `conditional`. It is empty for other statuses.
  * `capture_window` identifies the selected bits and events in a replayed
    violation, even without VCD output. A replayed periodic violation has
    its own `periodic.capture_window`. Use the corresponding `trace` for
    each window. All steps count from 1.
    * `source_bit` names the selected changing bit. `receiver_bit` is
      present when a particular receiving bit is known. Names use the
      same relative paths as the trace. A `role` of `copy` means the
      receiver follows the source for either source value and either
      previous receiver value under this trace's other inputs. This
      describes one capture. It does not prove a permanent wire.
      For `dependency`, the source contributes through logic. Optional
      `control_only: true` means all known routes for this bit pair are
      control routes in a complete edge map, such as a MUX selector or
      read address. A different bit of the same word may carry data.
      An absent flag leaves that structural role unspecified.
    * `previous_clock_step` is the preceding edge of `dest_clock` or
      `null` before the first such edge in the trace. This is the
      modeled clock edge. A gated receiver may skip that edge.
    * `change_step` is the first confirmed change in this window, or
      `null` if unavailable. `capture_step` is the final trace entry.
  * With `--data-hold-vcd <dir>`, a `violated` check also has `vcd` (the path as
    written, relative to the working directory if the option was relative)
    and `vcd_capture_step` (the last entry in `trace`, numbered from 1).
    `vcd_change_step` identifies the first confirmed source change in that
    capture window when known. See [Data-hold waveforms](#data-hold-waveforms).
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
  empty/full generation, the addresses of the memory or reset sequencing.
  * `Ac_cdc13` keeps the storage path at CAUTION if the same binary
    counter indexes the memory and the write condition is a proper
    nonempty subset of the pointer enable terms. This requires single
    guarded writes and simple conjunctions of one-bit signals with
    matching polarity. Check whether the missing guard can allow a
    write while full. Other guard shapes remain unverified.
  * `Ac_cdc13` also applies when a model of the logic shows that the memory
    can be written while the write pointer waits for the read side: a change
    of signals that come from the read pointer, or if none of them can, from
    logic that is not modelled, would let the pointer go on. The write overwrites
    an entry unless the FIFO always leaves the one at the write address free, such
    as one that stops a word early, or the logic before the FIFO never asks for
    it. This covers every bit, in memories of up to 16,384 bits. It can miss a
    write whose address has a counter of its own, and does not look for one while
    the pointer stays for a reason of its own side, such as no request. It does
    not decide about a write that is possible while the pointer waits but reads
    what the pointer waits for, such as a full flag with the wrong polarity, or
    that signals which the pointer does not read could prevent, such as a late
    copy of the full flag or the output of a gate primitive. The same goes for a
    pointer that is not modelled, or that waits for such logic and at other times
    for the read pointer. A large memory whose bits are written on thousands of
    different conditions can be too much as well. An INFO row of a memory without
    a decision says so in its `recommendation`.
  * Packed pointer stages such as `{tail, pipe} <= {pipe, word}` count
    when the pipe consists of whole words and shifts unconditionally.
    A tap on an intermediate word prevents full stage credit.
- Optional `source_file`, `source_line`, `source_column` and the equivalent
  `dest_*` fields locate each endpoint independently. Lines and columns
  start at one. Paths below the run directory are relative to it. Paths
  outside it are absolute. For an FF, the location usually identifies
  the declared variable. It can also point to a procedural block or
  primitive instance. Otherwise an exact top-level port or a numeric
  select such as `top.d[1]` uses the port declaration. A static hierarchical
  path can also identify an internal pin, net or variable. A selected
  struct member points to its field declaration. Match the endpoint
  name as well as the location when several instances share a definition.
- Optional `source_writes` and `dest_writes` arrays list the left-hand
  sides of assignments to a uniquely identified FF. Each entry uses
  `file`, `line` and `column` with the same conventions as the endpoint
  locations. JSON includes known sites for VIOLATION, CAUTION and INFO
  crossings with a declaration. Markdown also lists candidate writes
  separately from the endpoint declarations. These sites include reset
  branches. A trace may exercise only some of them. An absent list
  gives no conclusion about the driver.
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
clock paths. Toggle covers and flop-chain assertions sample the destination
clock on its active edge, including falling edges.
The standalone assertion module should be compiled alongside the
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
- `none` -- no synchronizer recognized. On an INFO `Ac_cdc01` with a
  `hold_check` and no `declaration`, no bit of the source reaches the
  destination, so there is nothing to synchronize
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
  RTL in any other form needs a proof on a model of its logic. At each
  clock edge the register must hold the standard Gray code of a count that
  stays or goes up by one. The count is another register of the same clock and
  width, which the code follows at once or one edge later, or the code
  itself. They must start from the constants of a reset or, without one,
  from initial values that fit together. The start values of the two pointers
  of a FIFO are not compared.
  A register driven only by one such counter and asynchronous controls
  may load the reflected Gray bits in a fixed permutation, as in a lookup
  table with reversed output bits. Outside reset each output must match
  a distinct Gray bit of the current counter for every input. The verifier
  then checks the reordered register for the same startup, reset, data-hold
  and unit-step transitions, including wraparound. This does not establish
  physical skew bounds or verify how the receiver decodes the word.
  A reset can change several bits at once. That is an asynchronous control,
  an input that is named like a reset or declared as one, or a register that
  depends on such inputs alone, like the last one of a reset synchronizer.
  It must be active for as long as those inputs are, so a pulse at an edge
  of a reset is a jump. A synchronous clear by any other
  signal is a jump, and so is an asynchronous one that the pointer itself
  decides about, at once or through up to four registers and their clocks.
  Logic without a model, such as a tri-state net or a module without a
  definition, counts with every signal at its pins or in its statements. If
  even these are unknown, the code is not proven. That goes for all such
  modules and for undriven signals if one of these modules connects by `.*`
  or to an interface, or if anything names a signal inside one (`u_ip.done`).
  A system task that slang does not know, such as `$fsdbDumpvars`, counts as
  one for simulation only: what it names is not looked at.
  Each proof has a limit of steps, and so have all those of a run together.
  A separate proof covers cyclic codes between 2 and 8 bits wide.
  The code can be the state register itself, or it can load a function
  of a single same-width slot counter on the same clock. All involved
  registers must share an asynchronous startup reset to zero. Starting
  at zero, svlens checks that each state can only hold or move to one
  fixed successor under all inputs. A separate counter must advance in
  binary order until wrap. The cycle needs at least four distinct codes,
  with a one-bit change per advance including the last-to-first step.
  States outside this cycle are excluded only after proving it is closed.
  `gray_ring=N` in the rationale records the number of slots. This covers
  `Ac_cdc04` and equal-depth reconvergence of different lanes of this
  bus. It cannot qualify FIFO pointers, clear duplicate synchronizers or
  establish physical skew and reset timing. See the
  [structural examples](../../bench/cdc_structural/README.md).
  An unproven encoding leaves the ordinary bus checks in effect.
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
  (`s != t` or `s ^ t`, t the stage after s). A stage is a flop, or one bit
  of a shift register with a constant index, such as `s[1]` of
  `s <= {s[0], req}`. A bit of a bus, of a shift register whose stages are
  wider, or of one that is written as a part (`s[3:1] <= ...`) counts only
  after a flop of its own has copied it. Where a flop holds other signals
  beside the request, only a copy of the request's bits counts. The stage
  must be the condition of an `if` whose true branch holds the load, the
  select of a `q <= c ? a : q` hold, the `iff` condition of the clock, or one
  side of `&&` / `&` in one of these; an `else`
  branch, a `case` item, `||` or `!` does not qualify. Every other signal
  the load conditions read, also in an `iff`, in the limits of a loop or in the
  condition of a `break`, `continue` or `disable` that can skip the load, must
  be a settled flop of the destination domain
  (the flop's own resets aside, see below), found by its declaration, and not
  a net, a port, a flop of another domain, a crossing's capture flop, a first
  sample of a top input or a synchronizer stage before `--sync-stages`. A field
  of a struct is found if one assignment, such as a reset, writes the struct as
  a whole; the flops of the fields read must then be settled, too. A loop
  counter or a temporary variable of the block stands for the signals it is
  computed from; after its loop, a counter also stands for what can end the
  loop early or skip it. Known limit: a variable that is not `automatic`
  and that a blocking assignment sets counts as a flop if the condition of
  a jump reads it.
  A synchronous reset is a signal with a reset name whose `if` always writes
  constants to all bits that the load writes, such as
  `if (!rst_n || clear) q <= 0; else ...`; `clear` must be settled. The name
  does not tell which level resets: `if (rst_n) q <= 0;` counts too. The reset
  is set aside only if no other condition of the load reads it and no unsettled flop
  can reach the control of this flop. A port, or a net whose driver svlens does
  not know, such as the output of a black box, of a UDP with a state, or of a
  task that svlens does not expand, then counts as a safe reset. Known limit: a
  reset in a `case` or `?:`, or one that clears an array in a loop, still counts
  as a load condition.
  The crossing is INFO only when `hold_check` proves that the source keeps the
  data until it is captured, and an `Ac_cdc15` CAUTION otherwise. A conditional
  capture that does not fit this pattern keeps its VIOLATION unless the same
  check proves it. Then it is `mux_sync` as well (see
  [Data-hold](#data-hold)). The crossing has no `sync_stages` and is not
  counted for `Ac_cdc03` reconvergence, except where the structure looked like
  a synchronizer before the proof (an `Ac_cdc03` CAUTION on the enable can then
  remain); the enable's own crossing carries the
  stage requirement, so with `--sync-stages 3` a 2-stage enable qualifies no
  data
- `pulse_sync` -- a registered consumer of two chain taps suggests a
  pulse detector. One that reads the first stage is an `Ac_cdc05` VIOLATION:
  compare the second stage with a third.
  A separate `Ac_cdc14` CAUTION keeps the counted chain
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
  while the synchronized request is active is not checked. This row covers
  the request and the acknowledge. A payload that the other domain captures
  under a condition has a crossing of its own, with a `hold_check`.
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

<a id="payload-hold"></a>

### Data-hold

This is a CDC protocol check. Physical hold time belongs to static timing
analysis. The JSON key remains `hold_check` for existing report readers.
A synchronized enable tells when the destination loads a payload. It does not
tell that the source still holds it. svlens therefore searches the states of
both sides for a capture whose payload changed after the previous edge of the
capturing clock, up to the moment of the capture. A capture that an
asynchronous control overwrites right after the edge does not count. A proof
covers that capture window. If a protocol also requires the sender to keep
the data stable after capture until it receives an acknowledgement, check
that requirement separately.

The search walks backwards from up to 64 destination bits at a time. Within a
group, it visits shared logic once and records which bits each source flop or
unmodelled expression can reach. Wider words use additional groups. This
summary selects the bits to examine. The data-hold proof still evaluates capture
conditions, clock gates and resets. Exhausting the temporal search budget
leaves the data-hold check unresolved. A separate structural check below can still
exclude a path at one edge.

The search can represent a long chain of copies by the position of a change in
flight. The first sampler, the output and any taps stay visible. A change of
clock ends the chain. Each stage must start at the same known value, copy
unconditionally on the same edge and retain its value on all other clocks.
The search first proves that another change cannot enter
before the previous change reaches the output. If this fails, it retries
with individual registers using the remaining budget. The original graph
still determines `sync_stages`, and a counterexample follows the individual
flops on each edge.

| `status` | Captured under a synchronized enable | Other conditional capture |
|---|---|---|
| `proven` | INFO `mux_sync`, `Ac_cdc01` | INFO `mux_sync`, `Ac_cdc01`; keeps its finding if `reason` adds a condition |
| `violated` | CAUTION `Ac_cdc15` | keeps its finding, with the trace |
| `conditional` | CAUTION `Ac_cdc15` | keeps its finding, with startup conditions and trace |
| `unproven` | CAUTION `Ac_cdc15` | keeps its finding |

Every further sentence in the `reason` of a proof is such a condition. The
capture also depends on a signal that no synchronizer has settled, the proof
relies on declared initial values, or it assumes that a pin that is not named or
declared as a reset, nor named as a test pin, stays inactive. A register that has
captured another word counts as settled if the source holds that word as well. A
capture under a synchronized enable is INFO in spite of these conditions, so read
them there too.

With `--extended-checks`, a direct input in a capture condition can be
local to the receiving FF under an SGDC `input -name ... -clock ...`
declaration. The launch and sampling edges must match. Distinct clocks
also need the same explicit domain, period and waveform with no overriding
asynchronous group. The bit remains free in the data-hold search.
`assumptions` records the input path and physical clock. When a proof
leaves primary inputs to the capture logic or clock gate unsettled,
`unsettled_inputs` lists their full signal paths once each. It can include
an input assigned to a different clock. See `reason` for other conditions.
To remove a structural warning on this basis, every affected lane must
copy a payload bit or retain its prior value under a locally qualified
enable. A raw foreign control, a payload bit used as a selector, or an
uncovered lane still requires review. Check delivery and eventual progress
separately.

If no bit of the payload reaches the destination after all, for example because
a function picks another element of the array, there is no crossing. `reason`
says so, and the row is INFO `Ac_cdc01` with `sync_type` `none`.

For a small cone the checker also tests whether the guards on a path can
hold together. For example, `valid = active ? data : other` followed by
`valid && !active` cannot pass `data` when `active` is receiver state.
Only registers with the same clock edge and asynchronous controls as the
receiver can supply a shared guard. Inputs and foreign registers may differ
between uses remaining after bit-model simplification. An opaque expression
with no possible payload dependency can take either value at every use.
In such cones the checker can retain
only guards seen with both polarities and let the other values vary.
A proof requires all destination bits to block the payload
and checks the clock, gate enables and asynchronous controls separately.
This rules out a direct dependency at one edge in the bit model. It makes
no timing guarantee and does not rule out effects through later registers.
If this bounded check is inconclusive the data-hold search continues.

A structural finding that remains undecided can receive a separate check
for wide cones after any search phase. Direct copies and unconditional
loads do not enter this check.
The check gets three times the per-crossing step allowance, capped at
65,536 steps. Reusing a receiver walk incurs the same step charge. Only
the receiver structure is shared across senders. The checker recomputes
the support of opaque expressions for each sender and treats unknown
dependencies as possible payload reads.

It tracks conditions necessary for each node to be zero, be one
or carry the payload. Only conditions shared by all alternatives survive a
merge. Up to 64 receiver-clock register bits with matching gates may act as
guards. Each must have the receiver's asynchronous controls or none of its
own. A bounded decision diagram can retain combinations of up to 24 local
guards or intermediate expressions built solely from them and constants.
An inherited default in an `if` / `else if` update can be represented as
one read with a combined write enable. Explicit reads in separate branches
can see different values of a foreign signal. Equal outputs under coherent
0 and 1 substitutions alone cannot exclude such paths.
The check must exclude payload influence on the clock, gates and
asynchronous controls as well as every D bit. This is also a single-edge
exclusion. If the check fails, the original diagnostic remains.

A payload with receivers in several domains (`Ac_cdc11`) stays a CAUTION even
when it is `proven`, because a proof covers one receiver.

A one-bit payload that an `if` loads and another flop copies after the capture is
reported as a flop chain (`two_ff`) and has no `hold_check`. The same load as
`en ? new : old` gives a `mux_sync` row with one.

`Ac_cdc15` is a VIOLATION when the payload changes at every edge of its clock
whatever the inputs do, and the clock periods are known and leave the enable
no time to arrive: with N required stages, the source period is shorter than
N + 1 periods of the capturing clock.

What a verdict means:

- Every clock can tick at any time. A proof holds for all periods and phases.
  A counterexample can need a clock ratio that the real design excludes, so
  compare its edges with the real periods.
- Every input can take any value at every edge. A counterexample can rely on
  an input that the surrounding design never drives that way. Declare such a
  protocol as `protocol-assumed` (see
  [Declarations](../cli-help.md#declarations)).
- A register that samples another clock just after its source changed gets
  the old or the new value. So does one that samples a register while an
  asynchronous control sets or clears it. The search only approximates how long
  the old value can be read, so a result that depends on it is `unproven`.
- A transfer that uses a request or acknowledge before `--sync-stages` stages is
  not `proven`. If only the capture reads such a value, the result can be
  `proven`, and `reason` names the value. An input pin that the capture reads
  without a synchronizer, or that opens its clock gate, is such a value.
  When two or more registers directly sample an early stage on the same
  clock edge, `reason` names up to four of them. For example, `ack_b` and
  `r2` can sample `r1` in parallel and resolve differently even if only
  `r2` enables the capture. This explains the open data-hold check without
  adding a second finding for the fanout. For a pair of first-stage
  readers, [Fanout Sensitivity](#fanout-sensitivity) can also show how
  one disagreement affects the payload.
- Early use of a synchronizer on one payload bit leaves the data-hold check
  open while the search checks the remaining bits. A changed capture on
  another bit under ordinary sampling takes priority. The result is then
  `violated`, with that bit in the main trace and no `fanout_check`.
  The structural finding on the synchronizer still applies.
- The search checks each receiving register's enable. With complementary
  enables such as `sel` and `!sel`, one register loads on each clock edge
  and each register still has a conditional capture. A direct reader that
  loads on every edge does not suppress a violation on a conditional reader.
  A data-hold proof for the conditional reader cannot clear the direct path.
- Asynchronous resets are active before the start and inactive after it. A pin
  is such a reset if it is named like one or if an SGDC file declares it, its
  field or its bit, or a net or child port that has its value or the inverse. The
  declaration of a bit goes before that of its word, and any declaration before
  the name. Two of the same width that disagree do not count. If the level is not
  the one at which the pin acts, `reason` says so.
  In a name, at most one letter or `ni` may follow `reset`, `rst` or `por` before the
  word ends: `aresetn`, `rst1_n`, `trst_ni`, `por_b`, but not `resetting`.
  `first`, `burst`, `worst` and `port` do not count. With an
  `n` as in `rst_n` or `aresetn`, only 0 can be the active level.
- Another pin counts as a reset if it alone brings the registers of the transfer
  on its clocks to fixed values. That does not apply to a pin that clears one
  side only while a named reset covers the same registers. Such a pin, and one
  that sets or clears only some registers, can do so at any time.
- A pin that can only keep a reset from a flop, such as a scan mode, stays at the
  value that lets the reset through.
- `reason` names every pin that the last two rules hold at a value, also behind
  a result that is `unproven` for want of a capture or a change. With a
  counterexample, only `assumptions` names them. Declare a real reset, and check
  that the others do keep their value.
- An input is a test pin if a word of its name starts with `test`, `scan` or
  `dft`: `test_en_i`, `testmode` or `scan_cg_en`, but not `latest`. If it can open
  a clock gate, it stays at the value that leaves the gate to its other enables.
  `assumptions` names a test pin that is held at a value, and `reason` does not. A
  pin that alone enables a gate can change, and so can one with another name. If
  that one only serves a test, tie it off for the run.
- A synchronous input is a reset if it is named like one, or declared as one in
  an SGDC file at the level that clears. On each clock that it acts on, directly
  or through flops that only delay it, it must also set every register that the
  search follows and that a reset or an initial value defines. The two edges of
  a clock count as one clock here, and so do its gates and dividers. The rule
  leaves out the payload, unless a bit of its register is the request, flops
  that copy another register, and flops that only follow other inputs, such as a
  synchronizer for another reset. The input is then assumed to stay inactive
  during a transfer, even if it resets only one side. Any other input can clear
  registers during a transfer.
- An input that selects a reset, such as a test mode pin, keeps its value. If
  the design also uses it elsewhere, tie it off for the run or the result can
  stay `unproven`.
- A register that takes its reset at a clock edge is defined if that edge comes
  during the reset, whatever value each register starts with. `assumptions` then
  says that the reset lasts until the register settles. If a pin has to open a
  clock gate for that, open it during the reset. The register is undefined if the
  reset stops its clock, or if a register that can start with either value can
  keep its clock gate closed. It is undefined as well if the gate needs a pin that
  selects a reset, or a pin that also decides when that clock runs. A divider
  without a reset has to toggle within 1,024 edges of its own clock.
- When a data-hold check depends on an unknown start value, the checker can retry
  with a longer reset. It follows up to 32 register bits on the same
  ungated input edge for up to 1,024 edges. Only pins held during reset
  and registers forced by active asynchronous controls start fixed.
  The counter phase remains free. For example, a two-stage request
  pipeline and an acknowledgement enabled every fourth tick can require
  six receiving edges. The report states the required reset length in
  the proof and its assumptions. Check the actual reset sequence before
  relying on the proof. A shorter reset can admit a counterexample.
- If `assumptions` names the payload as such a register, the reset also has to
  cover an edge of the receiving clock after the payload settles.
- A proof covers every allowed start value under its stated assumptions.
  An ordinary `violated` trace uses declared initial values where applicable,
  values forced by asynchronous controls, and zero for unspecified starts.
  If the result depends on the start, [Initial State Reachability](#initial-state-reachability)
  can supply a `conditional` trace.
- For an ordinary trace, `assumptions` names the resets, reset selectors
  and required start values that no reset defines. A `conditional` trace
  records its start values under `initial_state_reachability`.
- A clock gate with a latch is an enable: the flops behind it run on the source
  clock, and all of them see the same value of the enable. For rising edges that
  is `clk & latch` with a latch that is open while `clk` is low, for falling edges
  `clk | latch` with one that is open while it is high. Gates in a row count too.
  The latch samples another clock on its own, so it can still get the old value of
  a signal when a flop behind it gets the new one.
- Clocks count as one when an SGDC file gives them the same domain, period
  and edges. A counterexample that requires related or generated clocks to
  run independently leaves the result `unproven`.
- For an unlatched `receiver_clock & enable`, a change of the enable can
  itself cause a clock edge. If the search is inconclusive, svlens can try
  a counterexample with a free input enable held high from reset through
  capture. The gate then passes each rising edge of the receiving clock.
  The trace uses that clock, and `assumptions` records the enable value.
  This retry can only establish a violation. It skips reset, test and clock
  pins and respects explicit timing constraints on the gated clock.
- The delay of the payload against its enable, glitches and metastability are
  not covered. Constrain the path with `set_max_delay`.

The result is `unproven`, never `proven`, when the payload never changes after
the start or no capture can be reached from there, since a proof would say
nothing. It is also `unproven` if it depends on something that svlens does not
model or that is too large to search:

- latches other than those of clock gates, combinational loops, gate
  primitives, `alias` statements, `inout` nets, `x` and `z` values, modules
  without a definition, signals that nothing drives, even with an initial value,
  bits that several blocks or assigns drive, all the targets of a statement that
  assigns a bit twice (`{v, v} = w`; if only a loop or a signal in an index shows
  that, the left one counts), and variables of more than 16,384 bits. Blocks that write
  different parts of one array are told apart by constant indices and loops,
  also behind an address (`mem[addr][i*8 +: 8]`), but not by the addresses
- a port of the top module that stands for an expression, such as
  `input .word(data[7:0])`
- an array index that can be out of range, if the value read there matters
- functions that write an output argument or a signal of the module or
  that keep a value from an earlier call, `while` and `repeat` loops, `break`,
  `continue` and `disable`
- tasks outside a limited register update. A task or void function of the
  same module, with automatic or static storage, can
  use sequential blocks and simple `if` statements to schedule untimed,
  nonblocking writes to whole registers. The checker substitutes input
  arguments and keeps the order of writes and the conditions around each.
  Simple blocking updates to unguarded local bit vectors use the value
  at each statement. The `Setup_task` entry above describes the limits
  on substitution, statements and nesting. A `$signed` or
  `$unsigned` argument keeps the evaluation rules of its operand. Other
  calls in an argument require one input, used exactly once in an
  unconditional register write with no short-circuit operators or other
  signal reads in the task's expression. Hierarchical calls,
  side effects in arguments and unsupported statements can leave a receiver
  undiscovered. Check that the requested crossing appears before interpreting
  the absence of a violation.
- an `always` block that waits for an `event`, an `always_ff` without a clock
  edge, and a register that an `initial` block writes after a delay
- a division or remainder whose divisor may be zero. The model checks for
  a fixed one bit, then tries a bounded Boolean proof for correlated bits
  such as `x ? x : 1`. If the proof runs out of work the result stays opaque.
  Signed and unsigned division use up to 32 bits after sizing. Constant
  folding and unsigned shifts or masks for powers of two can also work at
  larger widths.
- a power of anything but 2, wide products of two signals, streaming
  concatenations, and system functions such as `$onehot` and `$countones`
- an `always` block that is very large once its loops are unrolled, such as one
  that writes hundreds of 32-bit registers in the branches of a `case`, or logic
  that is nested thousands of levels deep
- an unknown start value for which the startup search cannot reproduce a failure
- more than 96 control register bits after encoding eligible delays, too many
  states, or a transfer that takes thousands of clock edges. The search considers
  chains of at least 16 flops within a control cone of at most 1024 register bits
  for delay encoding. In a run of a whole chip, the logic around a block is
  part of every search. A run with the block as `--top` decides more

If only the capture reads such logic, the result can still be `proven`, and
`reason` says what the capture depends on. It can also be `proven` if the payload
is held whatever the value is, as when `$onehot(count)` only starts a transfer.
That goes for a register that an `initial` block writes, and for an `x` or `z`
value, an index, an operator or a system function, since svlens knows the signals
that these read. The other logic in the list could read any clock.

All searches of a run share one limit, so a run with many such crossings can
leave some `unproven` that a smaller run decides. The limits are counts, so a
verdict does not depend on the machine.

An input pin that passes logic before its first flop counts as synchronous to
that flop's clock, so another flop of this clock that copies the pin reads the
same value. A reset of the flop is not such logic. As in synthesis, an
`always` block that waits for signals and no clock edge is combinational logic
even if its sensitivity list leaves out a signal. A bit that a `unique`,
`unique0` or `priority` statement without `else` or `default` leaves unassigned
can have any value, but it is no latch. Assertions are ignored.

#### Initial State Reachability

This phase runs automatically when the data-hold search leaves a transfer
`unproven` because of an unknown start value. A longer-reset proof still
takes priority. If early use of a synchronizer prevents a proof after
reset settles, the checker also compares the reset release states below.
When they differ, it checks for an ordinary digital failure on guarded
receivers across the word before trying a hypothetical split. A witness
uses `initial_state_reachability` and the main trace. A `conditional`
result preserves the structural finding.
Check whether the reported power-up bits, reset duration, clock order and
first transfer are possible in the product before classifying it as a defect.

The checker follows one payload bit and one receiver through the complete
logic feeding them, including feedback. It uses the same bit model and BDD
engine as the main search. Each uninitialized four-state register bit can
start at either 0 or 1. Declared constant values stay fixed at power-up.
A nonconstant initializer, a delayed assignment, or a two-state variable
without a known start can prevent replay.

For two independent, ungated input clocks A (sender) and B (receiver), the
checker tries one through eight repetitions of AB and of BA during reset.
It keeps each distinct release state once. When several schedules produce
the same state, the report prefers eight pairs, then the shortest remaining
schedule, with AB first on a tie. The reset inputs stay fixed, so once a
whole pair leaves the state unchanged, further repetitions can be skipped.
It applies direct asynchronous controls before the first edge. Each edge
updates all clocked registers together using their previous values. Pins
outside the reset assignments are zero during reset. With no reset, operation
starts at power-up. An input can change at each operating edge and defaults
to zero unless the trace or assumptions specify its value.

The search walks backwards from a bad capture and tests each distance
against the computed release states. It requires two receiving edges after
release. Between those edges the sampled payload bit must change. On the
second edge the receiver must copy that bit and change value. The report
gives one concrete sequence. For example, the last two steps can read

```
clk_a edge: inputs send=1, d=1; data_a 0->1, data_b 0->0
clk_b edge: inputs none; data_a 1->1, data_b 0->1 (capture)
```

The phase shares the crossing's work budget. It reserves up to one eighth
of the remaining steps, capped at 65,536, before the optional longer-reset
retry. Each lane can use up to 96 register bits, 65,536 BDD nodes and
4,096 operating edges. Missing a witness leaves the result `unproven`.
Other reset lengths, simultaneous edges, metastability and physical timing
are outside this check.

#### Fanout Sensitivity

When an early synchronizer stage leaves a data-hold check `unproven`, this
phase looks for two registers that directly copy the first stage on the
receiving clock. The first stage must directly copy a sending register.
Each copy may invert its input. The experiment respects these inversions
in the transition test, the split and both control replays.
The experiment uses the two independent clocks, reset sequences, per-lane
limits and changed-capture test from [Initial State Reachability](#initial-state-reachability).
It keeps declared initial values and sets free power-up bits to zero.

1. The request changes on a sending edge A. The very next edge must be
   a receiving edge B that changes the first stage to the new value.
2. On the next B edge, one sampler takes the previous first-stage value
   and the other takes the new value. Either sampler can be delayed. A
   request change between these two B edges cancels this opportunity.
   All other edges use the ordinary digital register updates.
3. For a changed capture after this single disagreement, the checker
   replays the same startup, inputs and edges twice. Both samplers take
   the new value in one replay and the old value in the other. If either
   replay shows a changed capture on the same lane anywhere in the trace,
   the checker discards the candidate.

The checker reports a surviving trace in `hold_check.fanout_check`.
The main `trace` stays empty. The experiment leaves the data-hold status, rule
and severity unchanged. It tests the consequence of a hypothetical sample
difference. It cannot establish physical metastability or its probability.
If a packed word contains independent handshakes, the checker tries the
first sampler pair across the word, then any additional pairs identified
on their own lanes under the same clock and reset assumptions. It reports
one witness and names the corresponding stage in the data-hold reason.

The search first tests one shortest candidate per distinct release state
and payload-bit/receiver pair. If none survives, it revisits the releases
where a control failed. It follows the experiment and both controls from
the same reset state in breadth-first order, with identical inputs and
clock edges. It drops a path as soon as either control fails. This can
find a different input sequence of the same length or a longer trace.

Each retry stores at most 65,536 items, counting each distinct triple of
states and each input bit assignment saved to replay its incoming edge.
All attempts share the crossing's step budget. Missing evidence leaves
the question open. A surviving trace isolates the split for those inputs
and clock edges only. An ordinary failure with other inputs may coexist.

#### Reading a trace
Each entry is one edge of one clock: the inputs that it needs, then the
registers that it changes, as far as the verdict depends on them. For example:

```
clk_a edge: send=1, req 0->1
clk_b edge: r1 0->1
clk_b edge: r2 0->1
clk_a edge: aux=1, d[0]=1, data_a[0] changes
clk_b edge: data_b captures data_a[0], which changed since the previous clk_b edge
```

- An input that an entry does not list is 0 at that edge, unless `assumptions`
  says that it stays at 1. It is listed as 0 if that changes a register, as an
  active-low clear does. Before the first entry, such a clear is 1.
- An input has its value shortly before the edge, so it can set or clear
  registers of any clock there. It keeps the value until the next entry.
  `then load=1` is a change after the edge: at the moment when the registers
  change, or just before the next entry if a register there `still reads` what
  the input sets or clears.
- `between edges: load=1, busy 0->1`: the input sets or clears registers, and no
  clock ticks.
- `r1 still reads req=0`: r1 samples `req` while it changes, and gets the old
  value. `r1 samples ready=1` is the same for an input pin. Other registers
  read the new value of `req`, or the value that is listed for the pin. The latch
  of a clock gate is listed like a register: `u_gate.en_q still reads data_a=0`.
  If an input sets or clears at this edge what the latch reads, the entry names
  the register behind the gate instead. If the old value of either of two
  registers would do, the entry names neither.
- `if mode=0`: the entry needs this value of a register that svlens could not
  follow, such as one with several clocks.
- `count[2:1] 01->10`: the bits are in the order of the range, which follows the
  declaration. A clock that is one bit of a vector has its index, as in
  `clk[0] edge`.
- A register can have two asynchronous controls, such as a clear and a weaker
  set. If the clear ends while the set is active, the trace sets the register at
  once, as the circuit does. A simulator waits for the next event of the block,
  so it can differ there. Before the first entry, a register has the value of its
  reset even if its other control is active.

#### Direct capture data-hold

`--data-hold-direct DEST` selects an exact hierarchical destination from
`crossings[*].dest`. Wildcards and partial names do not match. Eligible
rows are structural `Ac_cdc04` CAUTIONs with `direct_capture: true`,
a `two_ff`, `three_ff` or `n_ff` chain, uniquely identified endpoints and
no existing `hold_check`. A warning explains an empty selection. It
identifies an existing data-hold result at the destination when available.
Requesting a diagnostic leaves that proof unchanged. The
existing category, severity, rule, synchronizer, declaration, waiver and
exit code are preserved. A direct copy alone gives no protocol guarantee.

The added `hold_check` has `direct_diagnostic: true` and its `reason`
starts with `Direct capture diagnostic.`
The same label appears in periodic evidence and waveform comments.
The direct search shares a separate allowance set by
`--data-hold-max-steps` (default 16,777,216) among
matching source words after the ordinary searches and retries. It uses
the configured depth and BDD limits. With `--data-hold-periodic`,
each violated direct check gets another search with the same share.
The optional checks do not draw on the normal retry allowance.

On an unconditional read, a change since the preceding destination
edge can violate data-hold even when both synchronizer stages work
as designed. A trace with no preceding destination edge describes a
change before the first sample in that trace. Inspect the receiving
protocol separately for mixed data, lost events or unsafe use.
A missing capture is inconclusive. For an idle source under declared
reset, `proven` requires a separate whole-word retention proof marked
`source_invariant` or `reset_invariant`. This proof leaves the structural
finding in place.

#### Periodic data-hold

With `--data-hold-periodic`, a violated data-hold check can include
`hold_check.periodic`. The primary finding, structural rule, exit code and
timing warnings still follow the free-clock search. The second search assumes
two primary clocks running continuously at their declared periods.
An endpoint behind a low-transparent latch and AND gate can use its
original clock when SGDC fixes the external enable pin active. The enable
must already be active during the low phase before the first rising edge.
The original RTL and the constrained bit model must agree on the clock
input for every lane. An internal case constraint alone cannot open a gate.
The enable can also come from an ungated FF on the same primary rising
edge. In this case the search evaluates the FF at each step. Overriding
that FF or clocking it from a different domain prevents the inference.
For these gated endpoints S and D count primary edges, including those
that do not pass through the gate.
It considers arbitrary initial offsets with distinct active edges.
SGDC `-edge` pairs participate in structural domain comparisons. They
do not lock the relative phase of independent clocks in this search.
A completed clocked update is visible on the next edge, as in digital RTL.
This excludes jitter, coincident edges and metastability. The check does
not verify delivery.

- `original_edges` lists the original events. S means a source edge, D a
  destination edge and ? an unsupported step. `original_order_possible`
  checks only the event order. Even an impossible order can have a different
  counterexample at the declared periods.
- `source_period_ns`, `dest_period_ns` and `cycle_edges` describe the repeating
  clock schedule. Both periods must round-trip through integer femtoseconds.
  The sum of the reduced period terms must be at most 16,384.
- `status` is `unsupported` when the clocks or original events cannot define a
  schedule. These rows omit the schedule and feasibility fields. A search
  that stops without a verdict returns `unproven` and can include its own
  `resource_limit` or `step_limit`. The diagnostic uses the depth and BDD
  limits. Outside the separate direct diagnostic, each violation receives
  the larger of its original allowance
  and an equal share of 67,108,864 steps. Rows still at the step limit
  share one further pool of that size when it increases the allowance.
  Each attempt respects `--data-hold-max-steps` (default 16,777,216).
- `proven` applies only under the listed `assumptions`. A `violated` result
  includes `edges` and `trace` for the scheduled counterexample. Each result
  has a `reason`. The primary trace remains in `hold_check.trace`.

See the [phase and delivery benchmark](../../bench/data_hold/README.md)
for a reproducible example and independent formal checks.

#### Data delivery

`--data-delivery FILE` adds a `Data_delivery` crossing with a
`delivery_check` object for each entry in the YAML `transfers` list.
All fields in the [sample contract](../../bench/data_hold/delivery.yaml)
are required. Each `name` must be unique. Signal paths can be relative
to the top or fully qualified. The checker uses the specified events
even when structural analysis finds no corresponding data-hold path.

- On a `source_clock` rising edge with `accept` high, save the pre-edge
  `sent` word. A second acceptance with a pending word is an `overwrite`.
- On a `dest_clock` rising edge with `take` high, compare the updated
  `received` register with the pending word. Different values cause a
  `mismatch`. Consumption without a pending word causes `unexpected_take`.
  Both words must have the same width. Eventual consumption is outside
  this safety check.
- One common reset edge sets all tracked registers and clears the pending
  flag. The primary input `reset` is asserted at `reset_active` (0 or 1).
  Declared SGDC resets follow their own polarities. All stay inactive
  during operation. Unconstrained inputs can change at every edge.
- `clock_model` requires two independent ungated rising-edge clocks.
  `free` allows either clock to advance next. `periodic` uses all possible
  initial phases under the [periodic data-hold](#periodic-data-hold)
  schedule and reports `source_period_ns` and `dest_period_ns`.
  Both models exclude coincident edges, jitter and metastability.

The object includes the resolved contract, `assumptions`, `status`,
`reason` and `trace`. Read the status even when the process exits 0.

- `proven` (INFO) excludes all three failures and requires at least one
  reachable correct transfer under the model.
- `violated` (VIOLATION) includes the `failure` and a counterexample.
  Each step records `edge` (S or D), primary `inputs`, sampled `accept`
  and `take` events, `sent`, `expected` and post-edge `received` as bit
  strings. An empty `expected` means no word was pending before the edge.
- `unproven` (CAUTION) covers unreachable traffic or a stopped search.
  The depth and BDD node limits also apply to delivery.
- `unsupported` (CAUTION) means the checker could not model the contract,
  such as an ambiguous driver, incompatible clocks or an unresolved reset.

#### Bounded transfer progress

To check a take deadline, add all three optional fields to one transfer
in the [delivery contract](../../bench/agent_review/progress.yaml).

```yaml
    progress_allow: allow
    progress_source_edges: 4
    progress_dest_edges: 6
```

This adds a separate `Data_progress` row with a `progress_check` object.
The safety row and its search budget stay independent. Use an active-high
scalar primary input for permission, distinct from the clocks and resets.
Both counts are positive decimal integers up to 4,294,967,295. The depth
and BDD node limits can stop a search before a verdict.

The monitor starts at a source acceptance with permission high. Both
counts start at zero. A subsequent low sample on either clock cancels
this obligation. Raising permission again without another acceptance
does not restart it. Additional acceptances cannot reset the deadline of
the oldest outstanding offer. Check overwrites in `Data_delivery`.

Take must occur **by the first destination edge meeting both thresholds**.
Count the current destination edge and exclude the acceptance edge. An
earlier take or a take on that edge meets the deadline. If one clock stops
before the threshold, this property cannot guarantee eventual consumption.
The model samples permission on each event and leaves it free before
acceptance unless the user has explicitly constrained it.

The object includes the delivery bindings, three progress fields,
`assumptions`, `status`, `reason` and a `trace` using the delivery step
format. Here `expected` identifies the oldest continuously permitted word
before the edge. `received` is the post-edge register value. Only the
delivery check compares those values.

* `proven` requires no reachable missed deadline and at least one reachable
  continuously permitted acceptance and take.
* `violated` has `failure` equal to `deadline`. The final event is a
  destination edge without a take. Later consumption can still be possible.
* `unproven` covers a search limit or no reachable permitted transfer.
  Invalid signal bindings or unsupported clocks yield `unsupported`.

Compare the [public examples and independent reference](../../bench/agent_review/progress/README.md).
In particular, a free-clock trace can place many destination edges before
the source publishes a staged word. Verify that the clock model fits the
interface before treating a deadline miss as a design defect.

#### Eventual consumption

When the deadline is `proven` or `violated`, inspect `progress_check.liveness`.
It asks whether a permitted acceptance always leads to a take if permission
stays high and **both clocks keep advancing indefinitely**. Other inputs
remain free on each edge unless constrained. This result covers all
reachable transactions under the contract. Its witness can involve a
different transfer from the one in `progress_check.trace`.

The nested object has `status`, `reason`, `trace` and, for a conclusive
result, `classification`. The checker tests for permanent blockage first.

* `violated`, `blocked` means a reachable pending state admits no path
  to a take while permission stays high. The trace ends on entry to such
  a state. Inspect the stored value and the conditions enabling the receiver.
* `violated`, `starvation` means recovery is possible from every reachable
  pending state, yet a repeating sequence can prevent a take forever.
  Replay the prefix once, then repeat the suffix starting at `loop_start`,
  a zero-based index into the full `liveness.trace`. The suffix advances
  both clocks and restores the state, including the periodic phase.
* `proven`, `eventual` means every such transfer eventually reaches a take.
  This can coexist with a missed deadline. Check data integrity separately
  in `Data_delivery`.
* `unproven` leaves the classification absent. See `reason` for the stop.

A deadline proof implies eventual consumption under these assumptions.
After a miss, a separate search drops the deadline counters and uses
fresh depth and BDD budgets. A limit during that search or trace
reconstruction preserves the deadline verdict and its original witness.
An inconclusive or unsupported deadline has no `liveness` object.
See the [two-clock examples and independent checks](../../bench/agent_review/progress/LIVENESS.md).

##### Replaying a recovery

For `starvation`, `progress_check.liveness.recovery` shows one way out of
the reported loop. Replay `liveness.trace` up to but excluding `loop_start`,
then zero or more whole loops, then `recovery.trace`. The recovery starts
from the same register values, pending word and clock phase. Permission
stays high through the final destination edge, where `take` is true.

* When `changed_inputs` is present, the checker found a destination edge
  where changing only that event's inputs enables a take. All previous
  events in this iteration match the loop. The map gives the new 0 or 1
  value for each changed primary bit. Apply them together. The checker
  minimizes the number of changed bits at the **first** such edge. Other
  assignments may work, including on later edges.
* Otherwise, a nonempty trace is a shortest permitted path to a take
  from the loop boundary. Earlier inputs can change. Under free clocks,
  the edge order can also change. Periodic clocks retain their schedule.
* An empty trace with a `reason` means recovery reconstruction stopped.
  The starvation result and original loop remain available.

Check the final `expected` and `received` values and review `Data_delivery`.
A take alone cannot certify data integrity or the next acceptance.
See [reproducible examples](../../bench/agent_review/progress/RECOVERY.md).

#### Source readiness after a take

Add `return_ready: ready` to a transfer to request a separate `Data_return`
row. Bind an active-high scalar readiness signal. The check works with or
without a [take deadline](#bounded-transfer-progress). See the [example
contract](../../bench/agent_review/return.yaml).

Every destination edge sampling `take` high must be followed by a strictly
later source edge sampling `return_ready` high. Both clocks must keep
advancing. Samples precede FF updates. A ready sample before a take gives
no credit, and another take cannot cancel a pending return. The checker
does not require a new offer or continued receiver permission. Inputs
remain free on each edge unless constrained by case analysis.

The `return_check` object contains the transfer bindings, `return_ready`,
assumptions, `status`, `reason` and `trace`. A conclusive result also has
`classification`. Its trace uses the delivery step format with `ready`
true only on a source edge sampling readiness. The `expected` word is
empty. Use `Data_delivery` to check what the receiver actually captured.

* `proven`, `eventual` requires at least one reachable take and a return
  to ready after every take on every fair continuation. The sender may
  accept a new word on the ready edge if an offer is present.
* `violated`, `blocked` has a prefix ending in a state from which the
  sender cannot become ready. Inspect the acknowledgment path and enables.
* `violated`, `starvation` has a repeatable suffix advancing both clocks
  without a ready source edge. A path to ready remains possible. Use
  `return_check.loop_start` and `return_check.recovery` as in
  [replaying a recovery](#replaying-a-recovery), with a final ready
  **source** edge. Permission can change throughout the return.
* `unproven` covers an unreachable take or a search limit. An invalid
  signal binding or unsupported model yields `unsupported`.

This property cannot guarantee another acceptance or detect readiness
asserted too early. Review delivery safety and the actual offer protocol
separately. The [return examples](../../bench/agent_review/progress/RETURN_READY.md)
include a lost acknowledgment on the second word.

#### Single-slot source handshake

Add `source_offer` to a transfer with `return_ready` to enable two
independent checks. Both bindings are active-high scalar signals.
The deadline fields are optional. The [example contract](../../bench/agent_review/source.yaml)
uses the same sender and receiver clocks as the delivery check.

```yaml
    return_ready: ready
    source_offer: offer
```

Use this contract only when the source has **one slot**, ready advertises
that slot even without an offer, and no additional condition can veto
acceptance. A queue with multiple free slots or a speculative ready signal
can legitimately have different behavior.

* `Data_ready` reports `ready_check`. An actual source acceptance occupies
  the slot until a destination take. Dropping receiver permission leaves
  it occupied. `early_ready` means ready was high at a source edge while
  the slot was occupied, even when no new offer occurred.
* `Data_accept` reports `accept_check`. Acceptance must equal
  `return_ready && source_offer` at every source edge. A refused handshake
  yields `missed_accept`. Acceptance with offer low yields
  `accept_without_offer`, including when both inputs are low.
  Acceptance with offer high and ready low yields `accept_without_ready`.

Each object contains the transfer bindings, `return_ready`, `source_offer`,
`assumptions`, `status`, `reason` and `trace`. A `violated` result gives
one `failure` and a shortest trace ending at the failing source edge.
Other shortest traces may have different causes. For a proof, `Data_ready`
requires a reachable acceptance. `Data_accept` requires a reachable edge
with both ready and offer high. A missing trigger or search limit yields
`unproven` if no violation was found. An unsupported binding or clock
model yields `unsupported`.

Trace steps extend the delivery format. `pending` is the slot state before
the edge. `ready`, `offer` and `accept` sample pre-update values on source
edges and are false on destination edges. `take` samples on destination
edges only. Neither source check requires clock fairness. Check eventual
consumption and the return to ready separately. See the [independent
labels and shortest trace lengths](../../bench/agent_review/progress/SOURCE_HANDSHAKE.md).

##### Acceptance failure modes

For a violated `Data_accept` check, `accept_check.failure_modes` contains
`missed_accept`, `accept_without_offer` and `accept_without_ready`. These
entries share one finding. The original `failure` and `trace` still give
a shortest counterexample across all three modes. Older reports may omit
`failure_modes`.

Each entry has its own `status`. A `proven` entry rules out that mode
under the supplied model. An `unproven` entry gives a `reason` for the
incomplete search. A `violated` entry gives a `trace` or, for the primary
failure, `primary_trace: true` to reuse the enclosing trace.

* `can_be_first: true` means the witness has no earlier `Data_accept`
  mismatch. The checker uses the shortest such witness even when a
  shorter path through a different error exists.
* `can_be_first: false` means every path to this failure requires an
  earlier acceptance error. The trace shows a shortest path including
  the earlier error.
* If the search finds a witness but reaches a limit while checking
  whether the failure can occur first, the entry stays `violated`.
  It retains the witness, omits `can_be_first` and gives a `reason`.

Only `Data_accept` errors count toward this ordering. Other rules such
as `Data_ready` may fail earlier. See the [examples and independent
state search](../../bench/agent_review/progress/ACCEPTANCE_MODES.md).

<a id="hold-waveforms"></a>

#### Data-hold waveforms

With `--data-hold-periodic` and `--data-hold-vcd` together, a periodic
violation adds `hold-N-periodic.vcd` beside the free-clock `hold-N.vcd`.
The index links both. The scheduled file uses its own trace, assumptions,
change and capture steps under `hold_check.periodic`. Its ticks also
represent logical events. Use the edge order for comparison, since the
pulse spacing does not reproduce the physical clock periods.

```sh
svlens cdc --top top design.sv --data-hold-vcd waves
svlens all --top top design.sv --cdc-data-hold-vcd waves
```

Open `waves/hold-index.md` for the current run. It links each waveform to
the source and destination names, RTL locations and the driving blocks
when uniquely identified. In a reused directory older files may remain.
The number in `hold-N.vcd` is the one-based position in the JSON
`crossings` array. The option works with every report format and selects
`hold_check.status == "violated"` regardless of severity. Conditional
witnesses and unproven checks are excluded. The default writes no waves.

The VCD shows a logical counterexample. The time unit is for display.
Step N occurs at tick 10 × N. In the example above, `late_change` marks
step 4 at tick 40 and `hold_violation` marks step 5 at tick 50.

* `source_edge` and `dest_edge` are event pulses. A step can also represent
  another clock or an asynchronous change between edges. On a replay
  that alternates both edges of the receiver clock, `dest_opposite_edge`
  marks the intervening selector updates. VCD comments give the exact
  sequence, assumptions and any reader-specific samples.
* `source_changed` marks each identified payload change. `late_change`
  selects the first one in the failing window. `capture` and
  `hold_violation` mark the final receiving event.
* `state` shows the payload bit and tracked state. `inputs` shows shared
  pin values selected by the solver. Inputs appear two ticks before the
  event. Changes marked `then` take effect at the event after sampling.
  Unavailable values are X, including the state after the final capture.
  No simulation of the receiver output or physical timing is implied.

## Versions
- `1.8` adds the `conditional` data-hold status, its `initial_state_reachability`
  evidence and a step-limit phase with the same name. Readers that only
  support three statuses should map `conditional` to `unproven`. Severity
  and exit thresholds are unchanged. Newer builds also emit optional
  `fanout_check` evidence, the `fanout_sensitivity` step-limit phase
  and the optional `path_exclusion`, `proof_kind`, `proof_label` and
  `data_hold_summary` fields.
- `1.7` adds the optional `hold_check` crossing key and the rule `Ac_cdc15`. A
  payload captured under a synchronized enable was always INFO `mux_sync`
  before. It is now an `Ac_cdc15` CAUTION unless the data-hold is proven, and a
  proof can turn an `Ac_cdc01` or `Ac_cdc05` VIOLATION or an `Ac_cdc04` CAUTION
  into INFO `mux_sync`, or into INFO `none` if the payload does not reach the
  destination. Some registers in unpacked arrays have a longer path (see
  [`source`](#crossings) above). `path` no longer lists what the assignment
  reads besides the source of the row.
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
