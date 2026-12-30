# connect_report.json schema contract (stable-now)

This document records the **stable-now** contract frozen in Phase 1B.
Fields added later for confidence / rationale / unsupported constructs remain provisional
until analytical-trust milestones explicitly freeze them.

`svlens conn --format json` (or `all`) writes this file. Paths in `file`
fields, and the file in a source-text finding's `port` and `detail`, are
relative to the directory svlens ran in when the file is below it
(`rtl/top.sv`), and absolute otherwise (`/ip/uart/uart.sv`), never `../`.

## Port network

`svlens conn --format json --network-json` also writes `connect_network.json`.
This is the additional `network-data` graph used by the HTML viewer.
Read peer wiring and selector bits from `connect_report.json` in the same
run. The network supplements those connections.

* `nodes` use the full hierarchical `name`. Port nodes carry `direction`,
  `width` and available declaration and binding locations. Local nets
  have direction `net`. An output with `dependency_unknown: true`
  lacks a summary of which inputs it can depend on inside its instance.
  Keep its external connections. A missing internal edge cannot rule
  out a path through that instance. The CLI trace labels candidate hops
  through such outputs as `[unverified through <instance>]`. Older
  reports can omit the field even when a summary was unavailable.
* `edges` use `source` and `dest` node names. A `binding` connects a port
  to a local signal. An `assignment` follows a recorded driver. A `copy`
  preserves the indicated bit order. A `dependency` can include logic or a
  registered capture. Ranges, when present, are inclusive. A `route_count`
  greater than one marks multiple routes.
* `truncated` marks the limit of 250,000 expanded dependencies. Missing
  edges can also reflect filters or an unavailable port summary. Absence
  alone cannot prove an open pin.

## Top-level keys
- `version` -- report format version, `"1.1"` (see [Versions](#versions))
- `tool_version` -- svlens version that wrote the report, e.g. `"0.4.0"`
- `top` -- the `--top` module
- `summary`
- `issues` -- active issues; these decide the exit code
- `waived_issues` -- issues matched by a waiver (always present; `[]` when none)
- `unused_waivers` -- `--waiver` file entries that matched no issue (always
  present; `[]` when none)
- `analysis`
- `connections`
- `bit_flow_gaps` (provisional)
- optional `diff` -- present only with `--diff`

## `summary`
- `connections_analyzed`
- `errors` -- active issues with severity `ERROR`
- `warnings` -- active issues with severity `WARN`
- `info` -- active issues with severity `INFO`
- `bit_flow_gap_count` (provisional)
- `bit_flow_gap_reasons` (provisional) — reason-to-count map whose values sum
  to `bit_flow_gap_count`
- `waived` -- number of entries in `waived_issues`

The exit code counts the active issues at or above `--fail-on` (default:
all), plus diff changes with `--fail-on-diff`, capped at 254; see
[`cli-help.md`](../cli-help.md#exit-codes).

## `issues[*]`
- `type` -- `WIDTH_MISMATCH`, `TYPE_MISMATCH`, `DANGLING_OUTPUT`,
  `MULTIPLE_DRIVERS`, `UNDRIVEN_INPUT`, `UNDRIVEN_NET`, `PROTOCOL_INCOMPLETE`, `CONVENTION`, `EXPECT_MISSING`,
  `EXPECT_FORBIDDEN`, `SYNTH_RISK`, `UNREAD_INPUT`, or `UNREAD_OUTPUT`
- optional `rule_id` -- the rule that reported a `CONVENTION` finding: a
  `--user-rules` checker id, or a built-in convention rule id (see
  [`cli-help.md`](../cli-help.md#convention-rules)). Each built-in
  `CONVENTION` finding has one since v0.4.0.
- `severity` -- `ERROR`, `WARN`, or `INFO`
- `port` -- the issue's locator: a hierarchical port path, a register path
  for an undriven capture input, a local wire path for `UNDRIVEN_NET`, or
  `<file>:<line>` for source-text findings. Waiver `pattern` / `source`
  entries match this value.
- Optional `sgdc_to` names the requested instance input for an
  [SGDC path](../cli-help.md#sgdc-connectivity-paths) issue. The output
  remains in `port`. The diff uses both endpoints even when there is no
  direct edge to report. Moving a rule to another line preserves its identity.
- `detail` -- for `UNDRIVEN_INPUT` on a connected port or register input, this lists
  missing ordinal input bits, for example `top.u.i — no driver for bits [1:0], [5:4]`.
  One finding covers all missing ranges on that input. Bit zero is the
  rightmost port bit, including for ascending declarations. If a field
  is undriven before an exact copy or a field reorder, the reported range
  is its final position at the input. For a bounded runtime read, a bit is
  missing only if all candidate sources for that position lack a driver.
  A runtime write counts as a possible driver of each candidate bit.
- optional `driver_overlap` lists inclusive bit offsets with multiple
  active drivers. These can include child outputs driven on every branch
  of a register or mux assignment. The `MULTIPLE_DRIVERS` error names the wire in
  `port`. Offset zero is the declared right bound. Adjacent intervals
  merge into one range within the same finding. In fixed unpacked arrays
  the rightmost word has offset zero, then offsets follow the packed bits
  within each word. For example, `wire [2:1] m [0:1][5:4]` places
  `m[0][5][1]` at offset 6 and `m[1][4][2]` at offset 1.
- optional `driver_sites` gives the known contributors to a conflict.
  Each entry has a `file`, `line` and `column` for the assignment target
  or the child output binding. A child output also names its full `port`.
  The inclusive `low` and `high` offsets describe the range driven by
  that site. Use `driver_overlap` for the contested bits. Sites without
  a reliable location are omitted.
- `UNDRIVEN_NET` is an opt-in error from `conn --check-undriven-nets`
  or `all --conn-check-undriven-nets`. One finding groups all proven
  missing bits read from an ordinary local wire of up to 4,096 bits.
  The checker handles direct reads, constant selects and reductions
  in continuous assignments, including wire initializers. It skips
  ambiguous child connections, aliases, primitives, unresolved instances
  and bits already identified at a receiving input or register. A fixed
  child slice leaves disjoint local lanes eligible.
  `--no-check-undriven` controls the input check independently.
- `UNREAD_INPUT` is an opt-in warning for an unreferenced integral input.
  `port` identifies the declared input in each instance. Partial use of
  a bus excludes the whole port from this check.
- With `--warn-partial-inputs`, a proven partial gap on the actual wire
  can have `severity` WARN. The bit ranges, origins and risk remain the same.
- optional `undriven_bits` -- for `UNDRIVEN_INPUT` or `UNDRIVEN_NET` with known ranges, an
  array of inclusive ordinal intervals such as `[{"low": 4, "high": 7}]`.
  A register input uses the destination register's bit positions. Its
  detail includes `register input`. A partial D input creates no D-to-Q
  connection. The same ranges appear in JSON issue diffs.
  A gap that gains any bit counts as one resolved finding and one new
  finding. Shrinking a gap alone does not fail `--fail-on-diff`. For older
  reports, svlens reads recognized ranges from `detail` and otherwise
  falls back to matching by issue identity.
- optional `undriven_origins` gives upstream local wire evidence for
  `UNDRIVEN_INPUT`. Each entry names a hierarchical `signal` and lists
  inclusive `bits` ranges with `low` and `high` relative to that wire's
  right bound. For example, a copy of `a[7:4]` into a four-bit input may
  show wire ordinals 6–7 and input ordinals 2–3. Only proven origins are
  included. Evidence can be partial and does not affect issue counts,
  severity or diff identity. The console and Markdown views display
  these origins and identify direct partial gaps graded by
  `--warn-partial-inputs`.
- optional `source`, `dest` -- for connection issues, objects describing the
  two ends of the connection
- optional `related_paths` lists additional connections affected by one
  width loss. Each entry has full `source` and `dest` port names without
  widths. Review these paths along with the representative connection.
- optional `port_widths` (provisional) lists the implicit port conversions
  established for a `WIDTH_MISMATCH`. Each entry gives the full port path
  (`port`), `direction` (`input` or `output`), declared `formal_width` and
  connected expression's `actual_width` in bits. A sized cast contributes
  its result width. The array follows source then destination order when
  both differ. A single issue may cover both conversions or have no
  recorded implicit conversion, for example if an inner cast loses bits.
  The same evidence accompanies waived findings and does not affect diff
  matching.
- optional `file` (source path of the finding or of the port declaration,
  emitted only when a trusted location is available)
- optional `line` (since v0.3.3, integer; emitted when known and non-zero)
- optional `column` (since v0.3.3, integer; emitted when known and non-zero)
- optional `source_binding`, `dest_binding` give the locations of the
  connected expressions as `{file, line, column}` with one-based positions.
  Use these fields to inspect instance wiring. The existing issue location
  still identifies the declaration for port findings. A local conversion
  without a peer can supply just the output or input binding. The console
  and Markdown views show the paths and available locations separately
  from the original message.
- optional `open_port` on a `DANGLING_OUTPUT` gives the parent-side source
  site as `{kind, file, line, column}`. The one-based position points to the
  port identifier in `.name()` for `explicit_open`, the comma or closing
  parenthesis ending an empty slot for `empty_positional`, or the instance
  name for `omitted`. An empty argument list omits all ports. The field
  requires both syntax evidence and a source location. For macro expansions,
  the position identifies the token as written in the definition or in
  an argument. A pasted name with no single source spelling has no
  `open_port` field. Its warning still appears. The main issue
  location still identifies the declaration. An explicit open can be
  intentional or unfinished, so all three kinds retain the warning.
  The field also appears on waived findings and does not affect diff matching.

## `issues[*].source`
- `instance` -- hierarchical instance path
- `port` -- port name
- `width` -- port width in bits

## `issues[*].dest`
- `instance`
- `port`
- `width`

## `waived_issues[*]`

The fields of `issues[*]`, plus `waived` and `waiver`:
- `type`
- optional `rule_id`
- `severity`
- `port`
- `detail`
- optional `source`, `dest`
- optional `file`, `line`, `column`
- `waived` -- always `true`
- `waiver` -- the waiver that matched

## `waived_issues[*].source`
- `instance`
- `port`
- `width`

## `waived_issues[*].dest`
- `instance`
- `port`
- `width`

## `waived_issues[*].waiver`
- `kind` -- `yaml` (a `--waiver` file entry) or `inline` (a
  `// svlens: waive` source comment)
- `file` -- the waiver file, or the source file of the inline comment
- optional `line` -- line of the inline comment (`inline` only)
- optional `index` -- 1-based entry number in the waiver file (`yaml` only)
- optional `id` -- the entry's `id`, when given
- `type` -- the waiver's `type` (`*`, an issue type, or a checker id)
- `match` -- the `pattern`, `source`, or inline `path=` that matched
- `reason`
- optional `owner`, `date` -- when given in the waiver file

## `unused_waivers[*]`

`--waiver` file entries that matched no issue in this run (also warned about
on stderr). Every entry that matches an issue counts as used, even when an
earlier entry already waived it. Each has the fields of
`waived_issues[*].waiver` for a `yaml` entry: `kind` (`yaml`), `file`,
`index`, optional `id`, `type`, `match` (the entry's `pattern` or `source`),
`reason`, optional `owner`, `date`.

## `analysis`
- `overall_score`
- `total_ports`
- `total_connections`
- `total_issues`
- `module_health`
- `coupling`
- `risks`

## `analysis.module_health[*]`
- `instance`
- `name`
- `total_ports`
- `connected`
- `errors`
- `warnings`
- `score`

## `analysis.coupling[*]`
- `source`
- `dest`
- `connections`

## `analysis.risks[*]`
- `level` -- `HIGH`, `MEDIUM`, or `LOW`
- `type` -- the issue type
- `port`
- `reason`

## `connections[*]`
- `source`
- `dest`
- `kind` -- `direct` when the extracted connection has exact structural
  evidence, including a sole unconditional blocking `always_comb` copy/select
  or simple same-width combinational forwarding through module ports;
  `approximate` for conditional or unsupported procedural/heuristic dependencies. This is not
  a design-correctness verdict.
- optional `source_bits`, `dest_bits` -- `{low, high}` ordinal bit offsets within
  the respective ports for supported constant-slice (including indexed `+:` /
  `-:` selects whose base and width resolve during elaboration), constant-indexed integral
  unpacked-array or nested constant-indexed packed-array element/bit (including
  packed fields in constant-indexed unpacked elements), constant-selected
  fields of packed-struct array elements (flattened to the aggregate packed
  vector's ordinal offset, including through ordinary module ports), plain
  packed-struct fields joined to a whole-struct module port at the declaring
  aggregate's ordinal offset, direct
  constant whole-interface integral-member slices (also paired with modport members or
  forwarded through direct interface-to-interface slice assignments),
  whole packed-array port, direct module-port forwarding across one or more
  combinational wrappers, a sole unconditional `always_comb` copy/select,
  positional concatenation flow, a resolved ternary
  arm's positional may-flow, or a simple implicit integral width change or
  explicit size cast of a resolved signal or unsigned concatenation. Signed high
  bits can appear as repeated one-bit links from the
  source sign bit.
  A fixed-size unpacked port with integral elements uses the total bit count.
  For equivalent named arrays of at most 4,096 bits, matching words are
  paired in declaration order across port bindings and whole-array copies.
  Offset zero is at the right bound of every dimension. For example,
  `logic [7:0] a [0:1]` connects `a[0]` to `b[5]` of a formal
  `logic [7:0] b [5:4]`, both at offsets 8 through 15. Dynamic indices
  keep each possible word approximate. An aggregate dependency without bit
  ranges can coexist with individual ranges. Missing drivers use the same
  ordinal offsets in `undriven_bits`. A single blocking element copy in a
  combinational `for` loop can retain exact word positions for up to 4,096
  iterations with resolved bounds and indices. The last write to each word
  wins. A one-bit mux with two different candidate words produces approximate
  data paths and a separate selector dependency. Equal arms retain the copy.
  In supported single-result combinational blocks, subsequent reads see
  prior blocking writes, including writes to individual bits in bounded
  loops with a local counter. The model checks each final output lane
  after the last write. A remaining dependency on an uninitialized lane,
  a runtime loop bound or an unsupported statement prevents this summary.
  The default report and both directions of `--trace` use the same local
  bit dependencies for supported packed expressions. A source bit affects
  a result bit if changing that source alone can change the result for at
  least one binary input assignment. For example, bit 1 of `x ^ (x >> 1)`
  depends on bits 1 and 2 of a four-bit vector. These paths remain
  `approximate`. A dependency does not prove an identity copy, driver
  coverage, four-state behavior or glitch freedom.

  The extractor builds Boolean functions for bounded combinations of
  bitwise and reduction operators, shifts, comparisons, arithmetic,
  indexed reads and conditional expressions. Integral casts within these
  expressions preserve intermediate truncation and sign extension. For
  example, assigning `2'($signed(i) >>> 1)` to four bits repeats the
  sign bit of the two-bit result. Division and remainder support signed
  and unsigned operands up to 32 bits after sizing when the divisor
  is provably nonzero. This includes a fixed one bit in `x / (y | 1)`
  and a guard in `x / (y ? y : 1)`. The extractor checks the divisor
  using the same input aliases as the result. If the proof fails, it
  falls back to ordinary traversal.
  Unsigned powers of two can use shifts and masks at larger widths.
  The extractor can follow a private wire
  when all its uses outside a single continuous driver are accounted for.
  A plain input binding can expose constants and repeated actual lanes.
  For example, a mux selector cannot change a lane shared by both arms.
  Other inputs remain independent. For a bounded `always_comb` block with
  one target variable, the extractor can evaluate ordinary `case`, priority
  `if/else` chains and indexed writes in statement order. A later enabled
  write supersedes an earlier write. This requires complete, blocking
  assignments, with at most 128 writes and 32 levels of statement nesting.
  A possible implicit hold causes the block to use the ordinary traversal.

  The local solver limits each value to 1,024 bits and a group of expressions
  to 64 input signals, 1,024 input bits (counting separate data and control
  reads), 32,768 Boolean graph nodes, 32,768 decision diagram nodes and
  32,768 dependencies. Further depth and work limits apply. An unsupported
  value, unknown literal or exhausted budget discards the partial function.
  Positional rules can still resolve some cases, including up to 131,072
  carry or borrow edges per expression. The report can omit unresolved
  paths and tracing can include additional possible paths.
  For an `approximate` whole-interface computed or guard read,
  ranges bound the accessed member lanes but do not prove expression-level
  bit correspondence or branch reachability. When a ternary expression
  falls back to positional mapping, its ranges describe possible arm
  positions. Guarded `if/case` copies of resolved integral nets can likewise
  provide positional `approximate` ranges while retaining a range-free may-flow
  row for transitive paths through unsupported conversions. A compile-time-known
  `if`, `case`, `casez`, or `casex` contributes only its selected branch; runtime selectors
  retain possible paths through unresolved branches. A selector that affects
  an output only as a control produces an `approximate` row without
  positional copy ranges.
  A bit that also supplies data can have a single ranged row for that pair. Ranges are omitted when even the
  accessed lanes are unknown.
  Runtime element selects and fixed-width `+:` and `-:` selects can produce
  positional `approximate` rows for reads, combinational writes and port
  bindings. For example, `x[i*4 +: 4]` with a one-bit unsigned `i` and an
  eight-bit descending `x` maps both nibbles to result bits 0 through 3.
  The index adds a separate control dependency. These rows
  describe possible paths. They do not identify the active lane.
  A narrow input select starts at destination ordinal zero. For direct
  mapped ranges without truncation, implicit zero-extension adds no source
  rows and produces a `WARN`. Implicit sign-extension can repeat the sign
  bit and produces one `INFO`. An explicit size cast to the input width
  or a single select beside constant padding carries no extension finding.
- optional `selector_bits` -- a list of control dependencies on an
  `approximate` connection, shared by default JSON, HTML and `--trace`.
  Each entry has one optional source ordinal `source_bit` and a list of
  inclusive destination intervals `dest_bits`. For example,
  `{"source_bit":0,"dest_bits":[{"low":0,"high":1},{"low":6,"high":7}]}`
  means source bit zero may affect the outer two pairs of an eight-bit
  output. The bit value is not copied to these positions. An omitted
  `source_bit` means the source lane is unresolved. A broader dependency
  can prevent narrowing the row to individual selector bits.
- optional `narrowing` -- identifies a net, output select or size cast that
  discards high source bits. A narrow net between two wider ports normally
  maps `{0, width - 1}` at both ends. A selected output can land at a
  different destination offset. For example, driving `n[7:4]` from an
  8-bit output and reading all of `n` maps source bits 0 through 3 to
  destination bits 4 through 7. An `ERROR` `WIDTH_MISMATCH` is reported
  once per narrow net, loss and driver: another sink of the same driver, or
  the other direction of a pair of inouts, shares the active issue's
  status. A waiver applies to the entire finding. Two drivers on one narrow net
  (tri-state outputs) are two findings. Each cast is its own finding,
  naming the input it is written in. The row stays `direct`: it is
  exact for the bits that flow.
- `status` -- `OK`, or the type of the first active issue on this connection

## `connections[*].narrowing`
- `net` -- the connected net, e.g. `top.n`
- `width` -- the number of low bits that flow
- `cast` -- `true` when an explicit size cast of the net, not the net
  itself, is this narrow

## `connections[*].source_bits`
- `low`
- `high`

## `connections[*].dest_bits`
- `low`
- `high`

A full-width exact `direct` row replaces a redundant range-free `direct` row
for the same source/destination pair. Partial exact rows and `approximate`
rows remain separate; the connection count is report rows, not unique port
pairs or verified physical paths. A clocked register is not treated as a
combinational forwarding step, whether inside one scope or across a module port.

Runtime expansion supports named fixed-size packed and unpacked arrays,
vectors and packed structs up to 4,096 bits. It uses the index type's
bounds and can evaluate binary expressions with one integral input of
at most eight bits. Each selection step allows up to 65,536 candidate
bit positions. An assignment with multiple candidate destinations
allows up to 65,536 source and destination part pairs. When expansion
is unavailable, range-free `approximate` dependencies may remain.
Interface-instance arrays are subject to Slang's elaboration limits.

## `bit_flow_gaps[*]` (provisional)

At most four source-ordered examples per reason (32 total) of assignments
with incomplete positional mapping for a concatenation, bit selection or
eligible binary operation. Signal-free tie-offs are excluded. The summary count includes
all qualifying elaborated assignment instances, not just the examples. A gap
may still have conservative approximate connection edges; the count is not
the number of missing edges or a recall estimate.

- `scope` — instance/generate scope containing the assignment
- `reason` — `candidate_limit` (too many part pairs), `width_limit`, `width_mismatch`, `missing_type`,
  `width_changing_conversion`, `state_changing_conversion`, `unflattenable_expression`,
  `unresolved_destination_range`, `unresolved_source_range`, or
  `nonstructural_source`
- `lhs_width`, `rhs_width` — elaborated assignment widths
- optional `file`, `line` — assignment location, when available

The positional graph currently caps individual assignments at 4,096 bits.
This list does not enumerate every unsupported RTL construct; ordinary
arithmetic and control-flow dependencies outside these bit-flow candidates
can still be approximate or absent.

## `diff` (with `--diff`)

The comparison against the baseline `connect_report.json`. With
`--fail-on-diff`, every added, removed or changed connection and every
added issue counts toward the exit code.

- `baseline` -- the `--diff` path as given
- `counts`
- `connections_added` -- connections in this run but not in the baseline
- `connections_removed` -- connections in the baseline but not in this run
- `connections_changed` -- connections present in both whose `status`, port
  widths or connected bits changed
- `issues_added` -- active issues not in the baseline
- `issues_resolved` -- baseline issues no longer active

Entries taken from the baseline (`connections_removed`, `issues_resolved`)
are copied as the baseline wrote them, paths included: a baseline written
before v0.4.0 can still show `../` in their `file`, `port` and `detail`.

Connections are matched by `source` and `dest` without their `[msb:lsb]`
range. The ranges and the `source_bits` / `dest_bits` of all rows between the
same two ports are compared as a set, so a width change on the same
connection is one changed connection and a reordering of its rows is none.

Issues are matched by `type`, `severity`, `rule_id`, `port`, `source` and
`dest`, using `detail` only to pair duplicates: a reworded detail is not a
change, but a severity change is a resolved issue plus a new one. Source-text
findings, whose `port` is `"<file>:<line>"` and which carry a `file` field,
are matched by `type`, `severity`, `rule_id`, `file` (the same trailing path
components, so `a.sv`, `../a.sv` and `/work/a.sv` match) and `detail` without
the leading `"<file>:<line>: "` echo, nearest line first. Inserting lines
above a finding or running from another directory is therefore not a change.

## `diff.counts`
- `connections_added`
- `connections_removed`
- `connections_changed`
- `issues_added`
- `issues_resolved`

## `diff.connections_added[*]`
- `source`
- `dest`
- `status`

## `diff.connections_removed[*]`
- `source`
- `dest`
- `status`

## `diff.connections_changed[*]`
- `source`
- `dest`
- `old_status`
- `new_status`
- `old_widths`, `new_widths` -- each row's declared ranges and connected bits,
  e.g. `[7:0] -> [15:0]` or `[7:0] bits 3:0 -> [7:0] bits 3:0` (`1 bit` for a
  port without a range), joined with `, `

## `diff.issues_added[*]`
- `type`
- `severity`
- optional `rule_id`
- `port`
- optional `source`, `dest` -- full port paths (strings) of a connection issue
- `detail`
- optional `file`, `line`

## `diff.issues_resolved[*]`
- `type`
- `severity`
- optional `rule_id`
- `port`
- optional `source`, `dest`
- `detail`
- optional `file`, `line`

## Versions
- `1.1`, first written by svlens 0.4.0. Differs from `1.0` by the
  `tool_version`, `waived_issues` (and `summary.waived`) and
  `unused_waivers` keys, the optional `diff` (with `old_widths` /
  `new_widths` on changed connections), `connections[*].narrowing`, and a
  `rule_id` on every built-in `CONVENTION` finding; and a source-text
  finding's `port` is `<file>:<line>`. `--diff` still reads a `1.0`
  baseline: its built-in `CONVENTION` findings, which have no `rule_id`,
  pair with a current built-in finding with the same `detail` and the same
  other fields, so an unchanged design shows no change. A `--user-rules`
  finding, or another built-in rule, on the same port is still a change.
- `1.0` -- the Phase 1B contract.

## Out of scope for Phase 1B freeze
- confidence levels
- heuristic / rationale annotations
- complete unsupported construct summaries
