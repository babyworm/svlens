# Waiver and baseline guidance for large SoC designs

`svlens` is intentionally positioned as a **pre-signoff structural analysis** tool.
On large SoC-scale RTL, the right workflow is usually:

1. run the tool on the full elaborated design,
2. separate tool noise from real design risk,
3. record reviewed intent in waiver files,
4. use baselines / diffs to keep CI focused on new changes.

This document captures the current recommended workflow, plus the replay
results from two large open SoC designs that were used to tune the tool.

---

## Scope and goals

This guide covers:

- **connectivity baselines and CI gates** for `svlens conn`
  (`--fail-on`, `--diff`, `--fail-on-diff`)
- **CDC waivers and declarations** for `svlens cdc`
- **metrics baselines** for `svlens metrics --fail-on-regression`
- large-design triage on designs with many expected warnings
- how to keep CI actionable after the first adoption wave

It does **not** redefine severity semantics:

- `ERROR` / `VIOLATION` still deserve review first
- `WARN` / `CAUTION` often need project context
- `INFO` should usually be tracked but not block CI (`svlens conn
  --fail-on warn` or `--fail-on error` keeps it out of the exit code)

---

## What the large-SoC replay showed

The following large designs were replayed against current `main` after the
false-alarm reduction work landed:

| Design | Top | Mode | Result |
|---|---|---|---|
| Cheshire | `cheshire_soc` | `conn` | `182` connections, `0` errors, `238` warnings |
| Cheshire | `cheshire_soc` | `cdc` | `0` violations, `7` cautions, `2` info |
| PULPissimo | `pulpissimo` | `cdc` | `0` violations, `16` cautions, `4` info |

### Key takeaways

- The highest-confidence false alarms that were observed during early SoC
  replay are now handled in-tool:
  - optional `id_queue`-style `exists_*` inputs disabled by `exists_req_i == 0`
  - intentional `isochronous_4phase_handshake` crossings
  - intentional `syncreg` crossings
  - combinational-only debug/JTAG mux logic being mistaken for FF state
- Large SoC designs can still produce **many warnings/cautions** even when
  hard failures are gone.
- That makes **reviewed waivers + baselines** essential for day-to-day CI use.

---

## Recommended adoption sequence

### 1. First connectivity snapshot

Generate a machine-readable report for the whole design:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn
```

If your design intentionally contains many no-connect or tie-off ports, try:

```bash
svlens conn -F filelist.f --top soc_top \
  --ignore-nc --ignore-tie-off \
  --format json -o reports/conn
```

### 2. First CDC snapshot

Prefer JSON plus your best available clock intent:

```bash
svlens cdc -F filelist.f --top soc_top --format json -o reports/cdc
```

With timing intent:

```bash
svlens cdc -F filelist.f --top soc_top --sdc clocks.sdc --format json -o reports/cdc
```

or:

```bash
svlens cdc -F filelist.f --top soc_top --clock-yaml clock_domains.yaml --format json -o reports/cdc
```

### 3. Review before waiving

Use this order:

1. `ERROR` / `VIOLATION`
2. repeated `WARN` / `CAUTION` families
3. remaining noisy-but-intentional project conventions

### 4. Freeze reviewed intent

- connectivity: record reviewed patterns in a conn waiver file
- CDC: record quasi-static / async-input / protocol intent in a declaration
  file (`--declare`); use a CDC waiver file only for reviewed exceptions
  that are not a statement about the signal's intent
- connectivity CI drift: compare new reports against a reviewed baseline

---

## Connectivity baseline strategy

`svlens conn` supports **waivers**, **severity gating** and **JSON diffing**.
Its exit code is the number of counted issues (capped at 254), so each of
these decides what a CI job fails on; 255 always means the tool itself
failed (bad option, unreadable input, compile error). See
[`cli-help.md`](cli-help.md#exit-codes).

### Use waivers for stable intent

Good candidates:

- intentional debug outputs left open
- well-known test-only ports
- permanently unused ports in validated wrappers

### Use severity gating for the first CI gate

`--fail-on <level>` counts only active issues at or above `error`, `warn` or
`info` (the default, which counts every active issue); `--fail-on none`
counts none:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn -q --fail-on error
```

### Use diff baselines for regression control

Good candidates:

- block-level reports already reviewed once
- top-level reports with many legacy warnings
- CI flows where the goal is “no new connectivity regressions”

Store a reviewed baseline once:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn
mkdir -p baseline
cp reports/conn/connect_report.json baseline/connect_report.json
```

**Mature CI gate** -- in CI, count only changes against that baseline:

```bash
svlens conn -F filelist.f --top soc_top --format json -o reports/conn \
  --diff baseline/connect_report.json --fail-on none --fail-on-diff
```

- `--fail-on none` stops legacy issues from counting.
- `--fail-on-diff` counts each added, removed or changed connection and each
  new issue, so the job exits 0 on an unchanged design and with the number of
  changes (capped at 254) otherwise. Resolved issues do not count.
- A connection changes when its status, its ports' declared widths or its
  connected bits change. An issue whose severity changes (a `WARN`
  zero-extension that becomes an `ERROR` truncation) is a new issue plus a
  resolved one, so it counts too, even when the severity goes down.
- The comparison is printed and written to `connect_report.json` under
  `diff` (`counts`, `connections_added` / `_removed` / `_changed`,
  `issues_added`, `issues_resolved`).
- A missing, unreadable or malformed baseline exits 255; the gate never
  passes on a baseline it could not read.
- Line shifts and a different working directory do not count as changes for
  source-text convention findings: they are matched by type, severity, rule
  id, file (trailing path components) and message, nearest line first.
- After reviewing the reported changes, refresh the baseline with the new
  `connect_report.json`.

### Suggested connectivity rollout policy

| Stage | Policy | Flags |
|---|---|---|
| Initial bring-up | Review all `ERROR`, inspect major warning families | (none; read the report) |
| First CI gate | Fail on active `ERROR`, allow reviewed legacy warnings | `--fail-on error` |
| Mature CI gate | Fail only on changes against a reviewed JSON baseline | `--diff baseline/connect_report.json --fail-on none --fail-on-diff` |

---

## Connectivity waiver format

Connectivity waivers use glob-style matching on the issue's `port` locator:
a hierarchical port path, or `<file>:<line>` for source-text findings. The
file is written as the reports write every path (relative below the run
directory, else absolute, never `../`), so match that form, e.g.
`/ip/uart/uart.sv:*`, not the `../ip/uart/uart.sv` you passed.

```yaml
waivers:
  - pattern: "*.o_debug*"
    type: DANGLING_OUTPUT
    reason: "Debug outputs are intentionally left open at SoC top"

  - pattern: "top.u_test_*"
    type: "*"
    reason: "Temporary test harness block"

  - id: CONN-007
    source: "top.u_legacy_block.i_unused_cfg"
    type: UNDRIVEN_INPUT
    reason: "Reviewed legacy optional port; wrapper leaves it intentionally open"
    owner: "soc-infra"
    date: "2026-04-05"
```

- `pattern` is a glob; `source` is an exact locator.
- `type` is `"*"`, a `--user-rules` checker id, a built-in convention rule
  id such as `input_naming`, or one of `WIDTH_MISMATCH`,
  `TYPE_MISMATCH`, `DANGLING_OUTPUT`, `UNDRIVEN_INPUT`, `PROTOCOL_INCOMPLETE`,
  `CONVENTION`, `EXPECT_MISSING`, `EXPECT_FORBIDDEN`, `SYNTH_RISK`.
- `id`, `owner` and `date` are optional and are copied into the report.
- Unknown keys, unknown types and a null `type` are errors (exit 255). A file
  with the CDC key `crossing` is rejected as a CDC waiver file.
- Waived issues never count toward the exit code. They are listed in
  `connect_report.json` under `waived_issues`, each with the `waiver` that
  matched (file and entry index, or the inline comment's file and line).
- An entry that matches no issue is warned about on stderr and listed in
  `connect_report.json` under `unused_waivers`, as in cdc. Every entry that
  matches an issue counts as used, even when an earlier entry already waived
  it.

An inline waiver is a source comment on, or on the line above, the
declaration of the issue's port (for connection issues, the driving output
port). The `reason:` text is required:

```systemverilog
// svlens: waive DANGLING_OUTPUT path=top.u_dbg.o_debug reason: debug-only port
output logic o_debug
```

### Connectivity waiver advice

- Prefer **narrow patterns** over broad `"*"` waivers.
- Prefer `source:` exact matches for one-off exceptions.
- Do not waive an entire subsystem until you have reviewed the individual issue
  family and know why it is safe.

---

## CDC waiver strategy

For a reviewed crossing tied to a specific destination FF declaration,
an inline directive is also supported on that declaration or the line above:

```systemverilog
// svlens: waive Ac_cdc01 path=top.u_sync.q_b reason: reviewed intentional crossing
logic q_b;
```

The rule, exact destination path, and nonempty reason are required. A
directive applies only to the matching path; unrelated crossings from the
same source remain active. The report records only that a source comment
waived the crossing (`waiver.source: inline_comment`); its `id`, `reason`,
`owner` and `date` are empty, so the reason lives in the source comment.
YAML waivers remain available for crossings that cannot be anchored to a
destination FF declaration, or when the report must carry the reason and
owner.

Use CDC waivers for **reviewed intentional crossings**, not for “unknown but
probably okay” paths.

Good candidates:

- debug-domain crossings that are architecturally intentional
- reset / bring-up sequences with known synchronization wrappers
- top-level lab / DFT structures documented by the owning team

Bad candidates:

- unsynchronized raw data crossings that were never architecturally reviewed
- crossings whose severity changed only because clock intent is incomplete
- broad pattern waivers used as a substitute for SDC / clock YAML

---

## CDC waiver format

Each entry waives the crossings its `crossing` or `pattern` matches.

```yaml
waivers:
  - id: WAIVE-001
    crossing: "top.u_dbg.req_sync_q -> top.u_core.req_q"
    reason: "Reviewed debug synchronizer path"
    owner: "soc-infra"
    date: "2026-04-05"

  - id: WAIVE-002
    pattern: "top.u_dbg.*"
    reason: "Reviewed debug-domain crossings in bring-up logic"
    owner: "soc-infra"
```

- `id` and a non-empty `reason` are required; `owner` and `date` are optional.
  Unknown keys are errors (exit 255); a conn waiver file is named as such.
- `crossing` is `"<source> -> <dest>"`; `pattern` matches either end. Both
  sides of `crossing` and `pattern` are **globs** (`*`, `?`); without a glob
  character the match is exact. Write `top.u_dbg.*`, not `top.u_dbg.` -- a
  trailing dot is not a prefix match. `[` and `]` match themselves, so a
  generate loop entry is written as reported: `top.g_ch[0].q`. A waiver that
  names a loop entry `genblk<slot>` (the form before v0.4.0) no longer
  matches, nor do some from before report version 1.7: for registers in
  unpacked arrays (`v[0]` for `v[1][0]`) and for a struct or a slice that is
  reset as a whole (`st` for `st.valid`, `s[1:0]` for `s[0]`). See the path form
  in `docs/schema/cdc_report.md` (`crossings[*]`).
- An empty file, or one that holds only comments or an empty YAML document,
  is an error; write `waivers: []` to waive nothing.
- A waived crossing is renumbered `WAIVED-n` and carries a `waiver` object
  (`id`, `source`, `reason`, `owner`, `date`, `original_id`,
  `original_category`) in `cdc_report.json`; Markdown shows "Waived by". For
  an inline source comment (`source: inline_comment`), `id`, `reason`,
  `owner` and `date` are empty.
- A waiver that matches no crossing is warned about on stderr and listed in
  `cdc_report.json` under `unused_waivers`. Every entry that matches a
  crossing counts as used, even when an earlier entry already waived it.
- In `svlens all`, pass CDC waivers with `--cdc-waiver` (and conn waivers with
  `--conn-waiver`).

### CDC waiver advice

- Prefer `crossing:` for specific reviewed paths.
- Use `pattern:` only for tightly-scoped ownership boundaries.
- Keep `owner` and `date` populated so waivers can be re-reviewed later.
- Remove entries listed in `unused_waivers` after a design or tool change.

You can generate a starting template with:

```bash
svlens cdc -F filelist.f --top soc_top --format waiver -o reports/cdc
cp reports/cdc/cdc_waiver_template.yaml waivers/cdc_waivers.yaml
```

The template suggests waivers folded by source signal (the `source_groups`
triage order), largest source first, each with an empty `reason`. A source
with two or more open VIOLATIONs (CAUTIONs too, with `--strict`) gets one
grouped suggestion, `crossing: "<source> -> *"`, whose comment states how
many open findings it covers (and the cumulative share up to that entry),
its rules, dest domains and distinct dests, and how many non-open
crossings from the same source it would also waive; mixed rules or dest
domains are flagged, because one waiver there can hide distinct real
problems among the noise. A source with a single open finding keeps the
exact crossing. When sibling sources under one prefix explode together --
the register-bank shape, e.g. a `u_reg` bank whose configuration registers
each fan out unsynchronized -- the template may instead suggest one
subtree entry, `crossing: "<prefix>.* -> *"`, folding those sources. A
subtree is suggested only when it is tight: the prefix has at least three
path components (a whole top-level IP instance is never suggested), at
least 3 distinct open sources and 20 open findings, and non-open crossings
from the subtree at most half the open count. The entry is source-side
only, so crossings into the subtree from outside are not waived; its
comment states the source count and the non-open collateral, and warns
that it also waives future sources added under the prefix. A grouped entry also waives any future crossing from that
source, so narrow it when only some destinations are reviewed. These are
suggestions only: copy the template out of the output directory before
editing (svlens never writes it over the `--waiver` file), fill in each
`reason` -- an unedited template is rejected when passed to `--waiver` --
delete the entries you do not intend to waive, then pass the file with
`--waiver`.


## CDC declaration format (`--declare`)

Pass one YAML file to `--declare` (`--cdc-declare` in `svlens all`). Its
`declarations` list can contain both signal intent and [divided-clock
phase](#divided-clock-phase) entries. Each needs a `kind`, a non-empty
`reason` and an `id` unique across the entire file after trimming whitespace.
`owner` and `date` are optional. Duplicate IDs, unknown keys or kinds and
empty documents cause exit 255. Use `declarations: []` to declare nothing.

### Signal intent

Use signal declarations only when a designer can establish the stated
guarantee. A configuration register might be stable during capture, an
interrupt held until serviced, or bundled data held by protocol. svlens
does not infer these guarantees from signal names or encodings.

```yaml
declarations:
  - id: DECL-001
    kind: quasi-static
    signal: "top.u_otp_ctrl.*.dout_gate_q"
    reason: "HW_CFG buffer written once at init; gate flips only on unlock/error"
    owner: "soc-infra"
    date: "2026-12-21"

  - id: DECL-002
    kind: async-input
    signal: "top.*.u_intr_hw.intr_o"
    reason: "level interrupt held until serviced; receiver tolerates skew"

  - id: DECL-003
    kind: protocol-assumed
    crossing: "top.u_usbdev.u_reg.* -> top.u_usbdev.*"
    reason: "config bundle held stable while the rdy synchronizer covers it"
```

- Signal declarations take one of three kinds, `quasi-static` (stable while captured),
  `async-input` (an asynchronous input whose level/protocol the receiver
  tolerates) and `protocol-assumed` (a protocol guarantee structure
  cannot prove). Clock phase fields are invalid on these entries.
- At least one selector is required: `signal` (a glob matched against
  the **source** signal only -- the declared intent is about the source),
  `pattern` (a glob matched against either endpoint, as in a waiver) or
  `crossing` (`"<source> -> <dest>"`, both sides globs). When several
  are given, any one matching is enough. Globs work as in waivers (`*`,
  `?`; no glob character means exact).
- A signal declaration downgrades only a matching **asynchronous**
  VIOLATION/CAUTION to INFO. It never touches an already-INFO crossing,
  and it does not apply to divided/related crossings (a quasi-static or
  protocol declaration does not prove phase, setup or hold, so those
  stay CAUTION for timing review), gated, exclusive, reset,
  port-boundary or single-clock records.
- The downgraded crossing continues the `INFO-n` series and carries a
  `declaration` object (`id`, `kind`, the selector used, `reason`,
  `owner`, `date`, `original_id`, `original_category`) in
  `cdc_report.json`; its rationale reads `declared: <kind> (<id>)` and
  states that the INFO rests on the designer's declaration, not
  structural evidence. Markdown shows "Declared by". The `sync_type` is
  unchanged -- a declared crossing with no synchronizer still reports
  `sync_type: none`.
- If a declared crossing retains a violated or conditional data-hold check,
  the terminal warns even with `--quiet` or `--group-by-source`. Check the
  original finding ID, the declaration and any periodic result. Conditional
  witnesses depend on the reported startup state. The summary counts these
  crossings separately. The INFO grade and exit code still follow the
  declaration. Verify that the real environment excludes the counterexample
  before accepting the downgrade.
- A declared crossing with unproven data-hold also warns. Read the search
  limit or other reason and verify the declaration independently. This
  warning contributes no counterexample to the summary.
- A waiver wins over a declaration on the same crossing (the crossing
  is WAIVED and carries no `declaration` object); the declaration still
  counts as used. Use a waiver for a reviewed exception that is not a
  statement about the signal's intent, and a declaration when the
  intent itself -- quasi-static, async input, protocol -- is the
  reason the crossing is safe. A declaration is not a timing exception:
  it emits no SDC constraint.
- A declaration that matches no eligible asynchronous
  VIOLATION/CAUTION is warned about on stderr and listed in
  `cdc_report.json` under `unused_declarations` -- including one whose
  signal is already synchronized (INFO) or only crosses divided clocks,
  so stale declarations surface instead of silently covering future
  crossings. Every declaration that matches an eligible crossing counts
  as used, even when an earlier declaration or a waiver already
  handled it.

### Signal declaration advice

- Prefer `signal:` naming the declared source as narrowly as the intent
  allows; a broad `pattern:` also covers future crossings from
  unrelated sources under the same prefix.
- State the mechanism in `reason` (when the value changes, what holds
  it stable, what the receiver tolerates), not just "known safe" --
  the reason is copied into every downgraded crossing's report.
- Keep `owner` and `date` populated, and remove entries listed in
  `unused_declarations` after a design or tool change: if structure
  later proves the crossing (a synchronizer appears), the declaration
  should go away with it.

### Divided-clock phase

Use one YAML document per declaration file. Duplicate keys or a second
document cause an input error. Run `svlens cdc --format json` first. For a CAUTION with
`relationship: divided`, copy the canonical `source_domain`, `dest_domain`,
`source_edge` and `dest_edge` from that row. Each edge must be `posedge`
or `negedge`. The match is directional and exact. Each name and edge must
identify a unique domain in this design. Literal numeric indices
such as `gen[1]` are allowed. Globs, signal selectors and duplicate
domain-and-edge combinations are errors.

For a synthetic example, take a falling launch edge at 5,000 ps and a
falling capture edge at 2,500 ps in the same reference window. Save this
as `phase.yaml` or append its entry to an existing `declarations` list.

```yaml
declarations:
  - id: CLOCK-DEMO
    kind: divided-clock
    source_domain: sdc_clk_a
    dest_domain: sdc_gen_clk_b
    source_edge: negedge
    dest_edge: negedge
    offset_ps: -2500
    reason: "Demo mode, falling edges at 5000 ps launch and 2500 ps capture"
    owner: "demo-sta"
    date: "2026-12-21"
```

```bash
svlens cdc --top generated_duty_cycle tests/cdc/basic/132_generated_duty_cycle.sv \
  --sdc tests/cdc/basic/132_generated_duty_cycle.sdc --declare phase.yaml --format json
```

`offset_ps` is a signed 64-bit decimal integer, capture time minus launch
time for the stated reference edges. svlens preserves the sign, does not
reduce the offset modulo a period and infers no other offsets. Verify the
mode, waveforms, setup and hold in STA. A phase entry adds `clock_phase`
to each matching divided CAUTION. It changes neither severity nor the
`--strict` exit code and emits no timing constraint.

Matching happens before waivers. A later waiver does not make a matching
phase stale. An unmatched phase warns on stderr and appears separately in
`unused_clock_phases`. The [OpenTitan audit](../bench/opentitan/cdc_audit/README.md#divided-clock-review)
generates a commented `clock-phases.yaml.txt` grouped by directed clock
pair and edges. Fill in verified offsets and reasons before enabling any entries.

---

## Suggested CI policy for large SoCs

### Connectivity in CI

Recommended progression:

1. fail on active `ERROR`: `--fail-on error`
2. store reviewed baseline JSON
3. run the mature gate in CI:
   `--diff baseline/connect_report.json --fail-on none --fail-on-diff`
4. only page humans for new connectivity regressions

### CDC in CI

Recommended progression:

1. fail on active `VIOLATION` (the default exit code counts VIOLATIONs;
   first-stage fanout `Ac_cdc05` and an unsynchronized foreign async reset
   `Ac_cdc06` already gate here)
2. keep reviewed intent in a CDC declaration file (`--declare`) and
   reviewed exceptions in a CDC waiver file
3. keep clock intent (`--sdc` or `--clock-yaml`) under version control
4. track `CAUTION` trends even if they do not block merges -- a passing run
   with open CAUTIONs prints `N caution(s) not gating` -- then fix or waive
   them and switch the gate to `--strict -q` so combinational-before-sync,
   reconvergence, wide-bus and output-fanout findings block merges too
5. raise `--sync-stages` only after checking which synchronizers it gates:
   with `--sync-stages 3`, 2-FF gray-code, FIFO-pointer and handshake syncs
   fail too

### Metrics in CI

Compare against the report committed on the main branch and fail on growth:

```bash
svlens metrics -F filelist.f --top soc_top -o reports \
  --baseline <(git show origin/main:reports/metrics_report.json) --fail-on-regression
```

The job exits 2 when a matched root's raw node count or logic depth grows or
the root becomes approximate, or when a new root has any logic. The baseline must be a complete report
written with the same `--roots`, `--max-depth`, `--max-for-unroll` and
lane-normalization options, and without `--topk`. Regenerate baselines
after upgrading svlens: cone semantics changed in v0.4.0. See
[`cli-help.md`](cli-help.md#metrics-reference).

### In every job

Treat exit code 255 as "the tool failed", never as a pass or a finding
count. In `svlens all`, check the exit code before reading
`svlens_summary.json`: a run that fails before compiling leaves the previous
run's summary in a reused output root.

---

## Interpreting the Cheshire / PULPissimo replay

These two designs are useful references for what “healthy but noisy” can look
like on a large open SoC:

- **Cheshire connectivity** still has many warnings after hard errors were
  removed. That is a baseline-management problem, not necessarily a tool
  failure.
- **Cheshire / PULPissimo CDC** now show reviewed non-zero `CAUTION` / `INFO`
  counts but no remaining `VIOLATION` in the replayed configuration.

That means the practical next step for similar designs is usually **waiver and
baseline discipline**, not more blanket suppression.

---

## Practical rules of thumb

- Review every new `ERROR` / `VIOLATION` as potentially real.
- Keep waivers **specific, owned, and dated**.
- Prefer **clock intent** over waiver growth for CDC.
- Prefer **diff baselines** over giant wildcard waivers for connectivity.
- Treat exit code 255 as a tool failure in every mode, never as a pass.
- Re-run SoC snapshots after upgrading `svlens`; a tool improvement may let you
  delete legacy waivers.

---

## Related references

- CLI contract, exit codes and option rules: [`docs/cli-help.md`](cli-help.md)
- install / offline usage: [`docs/install.md`](install.md)
- JSON report contracts:
  - [`docs/schema/connect_report.md`](schema/connect_report.md)
  - [`docs/schema/cdc_report.md`](schema/cdc_report.md)
  - [`docs/schema/metrics_report.md`](schema/metrics_report.md)
  - [`docs/schema/svlens_summary.md`](schema/svlens_summary.md)
