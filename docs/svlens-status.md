# svlens Implementation Status

Updated December 6, 2026

## December 6 verification

The default CLI passes 249 public-tool mutant/control comparisons and 246
structural comparisons. Regression coverage includes case-arm captures,
floating child inputs, generated clocks and drivers, computed interface
members, guarded data captures, input-delay reach, fast-to-slow one-shots,
and unpacked array lanes. The Earlgrey sample and control experiments are
recorded in the [benchmark results](benchmarks/opentitan-2026-11-30.md).

Four additional SpyGlass-style fault pairs cover premature request release,
free-running data during an ACK wait, a changing payload under a synchronized
capture enable, and reconvergence through a synchronized load guard. Each
pair requires its exact caution on the mutant and zero corresponding
findings on the control. The models exercise the CDC defect classes described
in the [Synopsys VC SpyGlass CDC datasheet](https://www.synopsys.com/content/dam/synopsys/verification/datasheets/vc-spyglass-cdc-ds.pdf).

The destination-side request/acknowledgment check also detects an ACK
expression forced high with REQ low. The tied-clock lint follows
elaborated aliases and instance bindings to a constant clock source.
Its fault pair requires `svlens:clock-tied-constant` on the mutant.

The asynchronous FIFO check detects a Gray pointer register that toggles
when no transfer is accepted. The fixture injects the fault into both the
read and write pointers. Selected older reset and clock fixtures also
require the native rule they exercise, with zero matching findings on
their controls.

The CDC command also detects a confirmed open child clock, acknowledgment
logic routed through uniquely driven aliases, and binary-to-Gray FIFO
updates that omit ready, omit valid, or advance unconditionally.

The CDC command reports `Ar_glitch01` at an asynchronous reset sink when
its decoded reset depends on multiple changing register bits. The
registered-decode control retains its existing reset classification.

An open input feeding a clock through continuous renames and nested ports
is traced back to the open port. For supported conditional ACK polarity
errors, the CDC report includes a caller input valuation. Opt-in SVA can
check that a request stays asserted until acknowledgment on a verified
`prim_sync_reqack` crossing.

`Ac_handshake01` and `Ac_handshake02` also trace the caller's request and
unbuffered payload through same-width, single-driver continuous aliases.
The injected faults release the request before ACK and change the payload
during an ACK wait. A separate control holds the changing payload lane
with a stronger driver to check that it is excluded from alias tracing.
Clocking outputs and compilation-unit procedural overrides also end the
single-driver proof. A dynamic-slice fixture exercises driver collection
through a compilation-unit function.

`Ac_cdc01a` also detects one-cycle active-low pulses from supported
reset-high registers feeding a two- or three-stage synchronizer. The check
uses SDC periods for asynchronous clocks with a destination period at
least twice the source period. In simulation, the destination missed
the injected conditional and feedback pulses at the tested clock phase.
In a 20-phase simulation sweep, each injected pulse was missed in 16
phases and the held controls crossed in all 20. The one-cycle proof
requires a single writing process and accounts for directly tied event
and reset controls. A synchronous reset can appear in either branch.

The 15 focused request, payload and active-low pulse pairs each produce
one caution for the expected rule on the injected variant and zero on
its control. Release and AddressSanitizer builds pass the full catalogs.

## Verification scope

### Checks supported by the current RTL model

- Connectivity and lint cover unconnected or undriven inputs, multiple
  drivers, widths, signedness, inferred latches, combinational loops, and
  supported hierarchical, interface and array connections.
- CDC covers synchronizer presence and depth, logic and fanout around a
  synchronizer, reconvergence, clock muxes and gates, and supported SDC
  clock declarations, relationships and primary input-delay coverage.
- RDC covers structural reset-domain crossings, reset synchronizer
  topology, unsafe reset deassertion patterns and decoded asynchronous
  resets with multiple changing inputs.
- Protocol checks cover specific request, acknowledgment, data-hold and
  FIFO pointer faults that can be derived from supported local statements.
  The fault-injection counts describe the checked mutant/control pairs.

### Checks that require additional evidence

- Handshake liveness, general data stability, and loss-free transfer across
  all legal state sequences require temporal properties and assumptions.
- Active-low pulse classification covers direct one-bit controls and
  local constant drivers. Compound guards, register-driven enables and
  unreachable competing writes can leave the classification undecided.
- Proving FIFO overflow or underflow requires reachability and occupancy
  analysis across both clock domains.
- Physical glitch width, reset minimum pulse width, clock skew, jitter and
  insertion delay require an implementation timing model.
- Reset sequencing that depends on power modes, firmware or an external
  environment requires that environment's behavior and ordering constraints.
- Unresolved aliases, opaque cells and unsupported behavioral expressions
  can leave individual paths undecided.

## Summary

The repository has one user-facing executable, `svlens`, with these modes:

- `svlens conn` — connectivity and structural checks
- `svlens cdc` — structural clock-domain crossing checks
- `svlens metrics` — RTL transformation complexity
- `svlens all` — runs all three modes over a shared compilation session

`svlens both` remains a backward-compatible alias for `all`. The previous
standalone binaries are no longer the primary interface.

## Implemented Architecture

### Common layer

- `svlens-common-lib`
  - common CLI helper logic
  - shared compilation frontend
  - shared filelist expansion

Key files:

- [`src/CommonCli.h`](../src/CommonCli.h)
- [`src/CommonCli.cpp`](../src/CommonCli.cpp)
- [`src/CompilationSession.h`](../src/CompilationSession.h)
- [`src/CompilationSession.cpp`](../src/CompilationSession.cpp)

### Connectivity layer

- `svlens-conn-lib`

Key files:

- [`src/ConnRunner.h`](../src/ConnRunner.h)
- [`src/ConnRunner.cpp`](../src/ConnRunner.cpp)
- [`src/ConnRunnerUtils.h`](../src/ConnRunnerUtils.h)
- [`src/ConnRunnerUtils.cpp`](../src/ConnRunnerUtils.cpp)

### CDC layer

- `svlens-cdc-lib`

Key files:

- [`src/CdcRunner.h`](../src/CdcRunner.h)
- [`src/CdcRunner.cpp`](../src/CdcRunner.cpp)
- [`src/CdcRunnerUtils.h`](../src/CdcRunnerUtils.h)
- [`src/CdcRunnerUtils.cpp`](../src/CdcRunnerUtils.cpp)
- vendored CDC implementation under [`src/cdc/`](../src/cdc/)
- vendored public headers under [`include/sv-cdccheck/`](../include/sv-cdccheck/)

### Metrics layer

- `svlens-metrics-lib`
- transformation extraction, cone analysis, normalization, and baseline diffing

Key files:

- [`src/MetricsRunner.cpp`](../src/MetricsRunner.cpp)
- [`src/metrics/TransformExtractor.cpp`](../src/metrics/TransformExtractor.cpp)
- [`src/metrics/ConeAnalyzer.cpp`](../src/metrics/ConeAnalyzer.cpp)

### Unified orchestration

- [`src/svlens_main.cpp`](../src/svlens_main.cpp)

`svlens all` runs `conn`, `cdc`, and `metrics` over one shared
`CompilationSession`, writes split output directories, and emits
`svlens_summary.json`. The summary contains exit codes, artifact paths, and
exact-signal links between conn issues and CDC crossings when both JSON
reports are available.

## Testing Status

The repository now includes:

- legacy connectivity unit tests
- unified CLI integration tests
- CDC utility/unit tests
- CDC pipeline tests
- CDC runner tests
- CDC golden integration tests
- imported CDC upstream tests
- metrics feature and determinism tests

Representative scripts:

- [`tests/test_integration.sh`](../tests/test_integration.sh)
- [`tests/test_svlens_integration.sh`](../tests/test_svlens_integration.sh)
- [`tests/test_cdc_golden.sh`](../tests/test_cdc_golden.sh)
- [`tests/test_metrics_features.sh`](../tests/test_metrics_features.sh)

## Current Validation Result

The full local regression on 2026-10-16 passed:

- `cmake --build build -j8`
- `ctest --test-dir build --output-on-failure -j8`
- `ctest --test-dir build-ubsan --output-on-failure -j4`
- **746 / 746 tests passing** in both builds

The shared inline-SV test helper now owns the slang driver for the full AST
lifetime. This removes a dangling-source dependency that could corrupt
hierarchical names and make CDC regressions depend on allocator behavior.
The full ASan regression also passes **746 / 746** when svlens is linked to a
separately built slang v10 at the same pinned commit with
`SLANG_USE_MIMALLOC=OFF`. The default installed slang exports mimalloc and the
same ASan test binary crashes inside `mi_free_block_delayed_mt` on standalone
DOT/JSON report tests. The opt-in prefix flow is documented in
[`docs/install.md`](install.md#addresssanitizer-validation). Branch CI runs
exercise that prefix and the parallel test suite. The default dependency
install remains unchanged.

The OpenTitan benchmark parser/evaluator suite passes 40/40 Python tests and
Ruff checks; branch CI runs the benchmark harness tests. Pinned AES and
full-SoC SVA elaborate with their RTL (0 errors;
the SoC's 12 implicit-conversion warnings also occur without SVA). The
benchmark gates AES's data-hold reference (1/1), six SoC 2FF/FIFO/req-ack
references (6/6), all 399 SoC assertion labels against JSON IDs (399/399),
and unchanged CDC classifications. These are structural emission and
elaboration checks, not protocol proofs.
An optional `make test-sva-sim` run with local Verilator 5.046 executes
generated 2FF, FIFO no-step, and SRC-to-DST req/ack-data properties: three
valid fixture runs pass and three intentional mutations trigger their named
assertions. The DST-to-SRC hold property uses `[*2]`, which that Verilator
version does not support; it remains Slang-elaborated but not dynamically
checked here. The pinned SoC SVA is also elaborated, not simulated.

The former 464-test figure predates metrics and is no longer representative.

## `--check-lint` Rule Families (2026-11-30)

`svlens conn --check-lint` reports every slang `-Weverything` warning as
`slang:<option>` plus the svlens rules below (`svlens:<rule>`). Each family
lives in its own source file under `src/lint/` and has its own Catch2 suite.

| Family | Source | Example rules |
|--------|--------|---------------|
| core | `src/RtlLint.cpp` | `comb-loop`, `blocking-in-ff`, `nonblocking-in-comb`, `case-incomplete`, `multi-driven` |
| procedural | `ProceduralLint.cpp` | `latch-inferred`, `sensitivity-missing`, `fsm-dead-state`, `fsm-no-reset`, `overridden-assignment`, `loop-var-modified`, `initial-block` |
| structural | `StructuralLint.cpp` | `output-read-back`, `input-bits-unread`, `partially-driven`, `tristate-contention`, `floating-inout`, `hierarchical-reference`, `recursive-function` |
| expression | `ExpressionLint.cpp` | `carry-loss`, `index-out-of-range`, `shift-overflow`, `compare-width-mismatch`, `constant-condition`, `constant-case-selector`, `x-assignment` |
| reset/clock | `ResetClockLint.cpp` | `reset-unsynchronized`, `reset-domain-crossing`, `reset-crossing-converge`, `partial-reset`, `async-reset-nonconst`, `clock-as-data`, `clock-gating-no-icg` |
| style | `StyleLint.cpp` | `legacy-always`, `body-parameter`, `parameter-in-package`, `eventlist-comma-always-ff`, `unit-scope-declaration`, `default-nettype-leak`, `interface-port-no-modport`, `unique0-priority`, `sequential-block-in-always-{comb,ff,latch}`, `loop-in-always-{comb,ff,latch}`, `input-without-var`, `output-without-var`, `inout-without-tri` |

The CDC structural rules (`svlens cdc`) were extended in the same pass:
struct-field and port-expression sources, inferred divided clocks, and
SDC `create_clock` coverage (fixtures `tests/cdc/basic/58`-`71`).

Fault-injection matrices (mutant vs. control, a case is detected when svlens
reports a rule on the mutant more often than on the control):

- Public-tool catalog (Verilator, slang, Yosys, Verible, svlint, Icarus):
  **246 / 246** (was 236 / 246). The last nine svlint style rules
  (`sequential_block_in_always_*`, `loop_statement_in_always_*`,
  `input_with_var`, `output_with_var`, `inout_with_tri`) are now `StyleLint`
  rules. `slang_missing_top` (recursive instantiation, so no top elaborates)
  counts as detected because conn/cdc/metrics now print every slang error
  (`file:line:col: error: message`) on stderr when elaboration fails; the
  matrix counts a mutant that fails to elaborate with a printed error, while
  its control elaborates, as detected.
- SpyGlass-class catalog (lint, CDC, RDC, clock/reset): **197 / 197**.
  The case-capture regression adds `Ac_unsync02_case_capture`: an async bus
  loaded inside a `case` must be a violation; the synchronized-selector
  control remains qualified. Public-tool coverage stays **246 / 246**.
  The new `Ac_cdc01` qualifier case captures bundled data under a
  synchronized valid ORed with a destination-local flop (mutant) or ANDed
  with it (control).
  `Setup_port01` is now a CDC Info finding: with an SDC loaded, a top data
  input that reaches a flop (through port connections, continuous assigns, and
  combinational blocks) without a `set_input_delay` is reported once per port.
  Clock and reset inputs are excluded. The matrix harness now passes the
  control's own SDC (`control_sdc`) to the control run.

OpenTitan false-positive gate (`top_earlgrey`, `--single-unit --check-lint`,
other checks off): 3758 LINT issues, of which 1246 are `slang:*` and 2512 are
`svlens:*`. The svlint-derived rules account for 2151 of them:
`sequential-block-in-always-ff` 631, `sequential-block-in-always-comb` 573,
`sequential-block-in-always-latch` 4, `loop-in-always-comb` 93,
`loop-in-always-ff` 16, `inout-without-tri` 14, and `input-without-var` /
`output-without-var` 410 each. The two port rules are aggregated to one finding
per module (3648 input and 2521 output ports without `var`); the others are
reported per always block or port. All are style findings: lowRISC RTL uses
`begin`/`end` in always blocks and `input logic` ports throughout. Before
them, svlens reported 361 `svlens:*` issues. `output-read-back` (193) dominates; it reports outputs read back
inside their own module, which is legal RTL and a style finding.
`parameter-in-package` (69, one per package) follows the lowRISC convention of
`parameter` in packages, mostly generated `*_reg_pkg`; it is a style finding.
`eventlist-comma-always-ff` (2) is the vendored PULP `dmi_jtag_tap`, which
writes `@(posedge tck_i, negedge trst_ni)`. `constant-case-selector` does not
fire. The other svlens rules each fire 1-16 times. After the CDC changes the SoC reports 247
crossings (3 violations, 223 cautions, 21 infos), up from 244. The three new
cautions are two `Ac_cdc02` paths from `sram_ctrl` `nonce_q` into the RAM
scrambler LFSR (gated branches of one root clock, which svlens already treats
as asynchronous) and one `Ac_cdc03` from `lc_ctrl.lc_done_q` into the
`pwrmgr` slow-domain synchronizer. All benchmark gates still pass.
Following packed-struct register fields across ports then grows the report
to 371 crossings (17 violations, 329 cautions, 25 infos). Two fixes bring it
to 364 (5 violations, 343 cautions, 16 infos): a capture condition computed
from synchronizer outputs (a `prim_pulse_sync` edge detect, a
`prim_sync_reqack` acknowledge) now qualifies a bundled-data capture, and
port clocks that pass through clock-free hierarchy levels share one domain
when they have the same upstream transparent alias. The qualifier check keeps the
boolean structure of the capture condition: the OR of every path that loads
the flop must only hold while a synchronizer stage (>= 2) from the source
domain enables it. A synchronized conjunct qualifies an AND (`v2 & lq`); an
OR needs every operand qualified, so `v2 | lq` with a local flop stays an
`Ac_cdc01` violation, as do two load paths gated on opposite levels of the
same stage. XOR, compares and arithmetic qualify only when every operand is a
synchronizer stage (`q2 ^ q3` edge detect); a ternary or case qualifies when
every selected value does (the `prim_sync_reqack` phase-corrected
acknowledge). Every leaf must be a synchronizer stage, a destination-domain
flop that receives no crossing, the flop's reset, or a constant. The SoC row
set is unchanged by this tightening. The 5 remaining
violations are 2 `spi_device` passthrough paths, the multi-mode `sram_clk`
TX FIFO pointer, and 2 `aon_timer` interrupts into `rv_plic`; each is
adjudicated in the [snapshot](benchmarks/opentitan-2026-11-30.md).

The case-capture traversal fix subsequently raises the SoC report to **368**
rows (**8 violations / 344 cautions / 16 infos**), with four source-adjudicated
additions and no removals or existing-row reclassification. Three TX order
case arms share one SPI shifter endpoint pair; one RX ordering mux feeds a
SPI capture flop. Both config registers use the peripheral clock and have no
synchronizer on these paths. Conn remains **97,726** rows. The expanded
case/default/wildcard/pattern/constant regressions pass with **868/868** CTest
and CDC golden; see the [row audit](benchmarks/opentitan-2026-12-01.md).

## Packaging / CI

Primary build/install flow:

- [`Makefile`](../Makefile)
- [`.github/workflows/ci.yml`](../.github/workflows/ci.yml)

Dependency bootstrap:

- [`scripts/setup-deps.sh`](../scripts/setup-deps.sh)

## Current Boundaries

- `svlens conn --check-lint` adds LINT issues. It re-runs slang with
  `-Weverything` plus dataflow analysis and reports every slang warning as
  `slang:<option>` (width loss, latches, unassigned/unused signals, implicit
  nets, case and literal hazards). Structural rules slang lacks are reported
  as `svlens:<rule>`: `comb-loop` (symbol-level SCC confirmed at bit level,
  with positional struct patterns, per-function argument summaries, and
  constant-branch pruning), `blocking-in-ff`, `nonblocking-in-comb`,
  `case-incomplete`, and `multi-driven` (tri-state excluded), plus the five
  rule families listed above. The two `multi-driven` findings on the pinned
  OpenTitan SoC are the dual-port RAM models that write one memory from two
  always blocks. A fault-injection catalog of
  246 cases from Verilator, slang, Yosys, Verible, svlint, and Icarus is
  detected at 246/246; see
  [`--check-lint` rule families](#--check-lint-rule-families-2026-11-30).
- Net declaration assignments (`wire w = expr;`) are continuous assignments
  in conn, CDC, and metrics, so they keep connections, CDC glitch/clock/reset
  paths, and transform cones that the equivalent `assign` keeps. They also
  count as combinational reads for `--check-synth` latch inference and as
  RTL context for `--check-convention` literal and `_d`/`_q` checks, so those
  gates can now report findings that were previously missed. Variable
  initializers (`logic v = expr;`) run once and are not drivers. The pinned
  OpenTitan SoC has two, both in `pwm_cdc.sv`; see the
  [net declaration snapshot](benchmarks/opentitan-2026-11-30.md).
- Modport members have per-signal edges and width checking; directly used
  whole-interface members gain direction-aware approximate edges. Direct
  constant bit/part selects of an integral member now preserve only the
  overlapping ordinal bits, including modport-to-whole-interface pairings;
  direct slice assignments can forward those bits across two distinct
  interface instances without conflating unrelated instances. Constant member
  selects inside computed reads or procedural guards retain only the selected
  input bits, but stay approximate; unsupported expressions remain whole-member
  may-flow. `always_comb`
  and `always @*` if/case/ternary glue add directed dependencies. A sole
  unconditional blocking `always_comb` copy or constant select preserves direct
  bit lanes; guarded, overwritten, compound, and legacy `always @*` assignments
  stay approximate. Resolved guarded `if/case` copies additionally expose
  positional approximate lanes, while their coarse may-flow remains available
  across later unsupported casts. Compile-time-known `if`, `case`, `casez`, and `casex`
  prune inactive branches in both procedural dependencies and whole-interface
  member-use inference; runtime selectors stay conservative. Generated
  if/for member uses and declaring-scope procedural aliases are covered by
  small positive/negative fixtures, along with nested forwarding, AXI-lite
  modports, fixed/genvar-indexed parameterized interface-array elements, and
  whole-array modport ports with positional lane mapping even when connected
  unpacked ranges have opposite directions, including fixed multidimensional
  arrays. Direct continuous copies between modport members now retain
  directed bit-flow without reverse aliases.
  Same-width combinational copies through ordinary module ports also retain
  positional source-to-sink paths across multiple wrappers; clocked outputs
  remain a barrier, and untouched ports are not bridged.
  A pinned PULP AXI 2×2 crossbar probe found 76/76 direct boundary
  member paths and no wrong-lane boundary links. Flattened packed-struct
  array fields now recover all four manager AW/AR address inputs to their
  same-lane internal decoder ports, with no opposite-lane route. Four
  source-backed master-response to slave-demux routes remain positional
  `approximate` candidates. Plain packed-struct fields through whole-struct
  ports add 24 manager-to-subordinate AW/W/AR data candidates. The 108-pair
  frame is a committed optional manual-dispatch CI job; it is not evidence
  of the crossbar's mux-selection correctness or whole-design precision.
  The fixture now uses independent runtime AW/AR addresses and request data
  per manager, plus independent subordinate responses. Its previous fixed
  `8'h10` addresses could not exercise the second address-map region despite
  the analyzer reporting that structural candidate route.
  A manual-dispatch Verilator run now completes 28 writes and 28 reads across
  14 route cases, including eight resets with accepted addresses
  or blocked B/R responses. Recovery requires a quiet window and fresh traffic
  without another reset. Corrupted-response and two omitted-reset negative
  controls must fail at their expected assertions. This does not exhaust
  arbitration schedules or prove CDC safety. Assertion/release offsets of
  1, 4, 6, and 9 ns check both clock levels functionally; physical reset timing
  is outside the model. Endpoints must share reset and discard old traffic;
  independent resets require a separate flush/isolation contract.
  Direct constant slices, elaborated indexed `+:` / `-:` part-selects (including
  generated banks and modport members), constant-indexed integral unpacked-array elements,
  nested constant-indexed packed-array elements/bits (including packed fields
  inside constant-indexed unpacked elements), whole packed-array ports, and positional
  concatenations up to 4,096 bits include ordinal source/destination ranges
  through simple assignment chains. Directly resolved simple implicit width
  changes and explicit size casts now map retained low bits and repeated signed
  high bits; unsigned concatenations inside size casts map retained operand lanes.
  Width-changing type casts that also change signedness, casts changing
  two-state/four-state representation, and computed width conversions remain approximate; non-identity conversions
  no longer produce a contradictory range-free `direct` alias. Arithmetic leaves
  and branch controls remain approximate. Pinned slang v10 rejects nonconstant
  interface-instance array indexes during elaboration. Nonintegral array
  elements and full branch-sensitive/cast dataflow remain incomplete.
  Runtime-indexed part-select starts remain range-free approximate may-flow;
  runtime-indexed element reads and combinational procedural writes now connect to structurally
  bound candidate elements as range-free approximate may-flow edges; fixed
  index and member mismatches are excluded, but the selected lane and branch
  reachability are not proven. Equal-width ternary arms with resolved ranges
  add positional `approximate` may-flow for each runtime branch; a known
  constant condition uses only its selected arm and does not mark an
  unselected whole-interface member as read. This does not prove selector
  reachability. Connection JSON labels every edge `direct` or `approximate` and
  counts unmapped positional assignment instances by reason, retaining up to
  four source-located examples per reason. This gap count is not a measurement
  of missing edges or recall.
- CDC uses SDC clock relationships and exceptions. Finite positive periods
  propagate through uniquely resolved SDC generated-clock divide/multiply
  chains and recognized unconditional or reset-only scoped RTL toggle
  dividers. Enabled toggles need explicit SDC timing. Invalid, ambiguous, or
  cyclic generated masters are not linked. Periods add a conservative
  fast-to-slow `Ac_cdc08` data-stability review hint but do not prove capture
  timing or change structural categories. Conditional wide-bus FF assignments
  now expose their guard signals and receive an `Ac_cdc08` review hint without
  downgrading an async violation. `Ac_cdc12` is heuristic;
  `Ac_cdc10` detects registered data used as an undeclared clock when a unique
  FF drives the clock origin through direct assignments or directed ports;
  unrelated same-named FFs are not guessed as drivers. External data-named clock
  inputs remain naming hints. Instance-scoped auto-detected clocks no longer
  merge across siblings by leaf name. Full reset-domain crossing analysis is
  absent. CDC JSON exposes FF reset usage by signal and destination domain as
  a first topology inventory. `Ac_cdc06`
  now requires a unique FF reset driver through direct assignments, port
  aliases, exact hierarchical references, or one-bit inversion, including a
  sole unconditional `always_comb` assignment and cross-instance paths.
  Clocked packed-struct member writes now create member-path FFs with their
  declared widths, and member reads can feed CDC FF edges; scalar reset-named
  struct output fields can be followed through directed ports. A constant bit
  of a packed reset vector feeding a scalar reset port can retain its unique
  aggregate FF driver. Separately registered scalar output bits in one reset
  vector now retain their own indexed FF source without merging sibling bits;
  dynamic selectors and duplicate FF paths do not guess one. Scan-mode reset
  muxes remain nontransparent, but `reset_usage[*].conditional_muxes` now
  inventories reachable, signature-checked two-input mux output/input/select
  paths without choosing a branch or FF driver. A mux ancestor vetoes unique
  FF provenance even when another direct alias reaches an FF; a direct route
  through an indexed reset-struct field can still retain its scalar FF driver.
  Immediate mux input nets and constant-selected elements are distinguished
  from computed-expression may-dependencies; non-identity width/state casts
  no longer form transparent CDC clock aliases.
  A mux selector fixed to 0/1 at elaboration follows only that input and can
  retain a unique FF source only when that chosen branch independently
  resolves to one; another alias does not substitute for an external branch.
  Runtime or X/Z selectors, competing immediate drivers, and mux cycles
  remain unresolved. None of the 29 distinct mux outputs in the pinned SoC has an
  elaboration-time fixed selector, so its CDC classifications are unchanged.
  The source-only SoC run sees
  5,319 reset paths with candidates across 29 distinct mux outputs (zero
  truncated traces); 5,288 paths expose branch FF candidates spanning 21
  distinct FFs. HMAC's input-0 branch reaches
  `u_0_sys.u_sync_2.q_o` in `clk_main_i`, but its mux output remains
  driver-unresolved. Conditional or multiply
  assigned procedural resets, ambiguous driver/inversion-polarity paths, and name-only
  matches are left unresolved. `reset_usage` includes the driver FF and source
  domain when every sink for that reset path agrees, plus `driver_inverted`
  when inversion parity agrees (false for direct/even, true for odd). A data
  2FF path does not waive an
  asynchronous reset use.
  A one-bit `~` or `!` on a mux input can supply a branch FF candidate;
  a fixed selector can retain the inversion parity in `driver_inverted`.
  Candidate FF entries now carry mux-input-relative inversion parity, with
  direct/inverted reconvergence reported as ambiguous rather than guessed.
  A wider inversion is not promoted to a reset alias. The pinned SoC counts
  and crossing classifications are unchanged by this local fixture coverage.
  Indexed reset-array branches and nontransparent reset logic remain incomplete.
  `Ac_cdc09` now reports the resolved hierarchical clock-net path, including
  direct port renames, so a same-named net elsewhere is not confused with the
  source in JSON.
  A matching SDC `set_false_path` now appears as `sdc_false_path` timing
  context without downgrading the crossing; an unsynchronized path remains a
  VIOLATION. Generated `cdc_constraints.sdc` is a review-only comment template
  with no executable false paths or guessed maximum delays.
  Declared physically/logically exclusive clock groups retain their
  relationship labels, but an unsynchronized crossing remains a CAUTION
  requiring mode-transition review; `--strict` makes that a failing gate.
  Static `[get_clocks {name ...}]` groups resolve to their clock names, and
  `-include_generated_clocks` expands literal roots through verified generated
  master chains, including forward-declared SDC children. Missing/ambiguous
  names or overlapping groups skip the relationship with a CLI warning;
  other Tcl options, wildcards, and dynamic selectors skip the parsed command.
  A unique, valid clock-pair `set_max_delay` is reported as a declared
  constraint, not measured path delay or a CDC waiver. Duplicate limits and
  clock-name collisions are marked ambiguous; invalid or pin/path-specific
  forms are skipped with a warning. Exception precedence remains unverified.
  Unsynchronized multi-bit async crossings still fail, but their recommendation
  now asks for coherent bus transfer rather than an independent 2FF per bit.
  Single-bit async crossings still fail too; their recommendation distinguishes
  a stable level from a pulse/event and requires clock-relationship review
  before choosing 2FF or a pulse/toggle transfer protocol.
- CDC source resolution no longer connects unrelated sibling FFs by matching
  a leaf name; a connected input port's actual net takes precedence over an
  inherited same-named wire.
- Direct assignments and directed module ports now preserve top-clock lineage
  across transparent buffers and clock-named struct output fields, regardless
  of instance declaration order. CDC JSON separately records root provenance
  through recognized one-input gates/dividers without merging their domains.
  FFs within generated scopes now prefer the nearest scoped clock over a global
  same-named source; an SDC generated clock at a child output pin follows its
  directed port connection, without applying to unrelated same-named FFs.
  Direct aliases and port connections inside instantiated generate scopes now
  use declaration paths for both root lineage and the FF's active clock net;
  inactive branches are skipped. Conditional muxes and unsupported clock cells remain
  incomplete; root equality must not be inferred as safe CDC.
- A connected `prim_sync_reqack_data` port signature now exposes both clock
  boundaries as CAUTION records without claiming the primitive is safe.
- `--emit-sva` produces covers for eligible unsynchronized crossings and
  stage-transfer assertions for unambiguous, equal-width 2FF/3FF chains
  without observed non-reset capture guards on receiving stages. A guarded
  FF can retain its structural sync classification without unconditional SVA.
  A verified `prim_fifo_async` Gray pointer can add a source-clock one-bit transition
  assertion. If its side-specific one-bit ready/valid ports are connected,
  it can also add a no-step-without-transfer pointer assertion. JSON links
  these alongside a stage assertion when applicable.
  A verified `prim_sync_reqack` request path can add the destination
  ACK-requires-REQ contract assertion. A fully connected, parameter-checked
  `prim_sync_reqack_data` with `DataReg=0` can add its direction-specific
  source-clock data-hold assertion, linked to the CAUTION crossing in JSON.
  Generic handshake liveness, FIFO full/empty correctness, and coherent data
  transfer assertions remain unimplemented. FF, reset, and
  clock paths in generated SVA now use AST declaration scopes; fixture tests
  compile the SVA module with its RTL, including a generate-array case.
- Metrics handles several procedural forms and approximate function calls;
  roots report maximum graph fanout and an uncalibrated gate-cost proxy.
  Calibrated cell estimates and video-specific classification remain
  unimplemented.
- Conn and CDC waivers use separate YAML formats. Both accept a scoped
  `// svlens: waive ... reason: ...` source comment; CDC requires a destination
  FF path. `--user-rules` registers YAML name checkers, but
  arbitrary AST/plugin registration remains absent.
- An installable CLI-backed Python API, source-backed VS Code conn/CDC
  diagnostics, and SARIF/PR-summary converters exist. In-process pybind11
  bindings and changed-file incremental analysis remain absent.
- Conn HTML has an interactive graph with search and port expansion. CDC HTML
  now supports module/category filtering and a selected crossing trace;
  a shared cross-mode trace view remains absent.
- The [latest OpenTitan benchmark snapshot](benchmarks/opentitan-2026-10-16.md) records
  semantically elaborated local results, and a scheduled/on-demand workflow
  uploads raw reports. The [latest on-demand run](https://github.com/babyworm/svlens/actions/runs/38762218763)
  passed its benchmark and SVA-elaboration steps. The generator substitutes
  generic OpenTitan primitives for source-only analysis. Four manually checked
  SoC FIFO crossings, one
  power-manager bundled-data path, and one LC-to-flash RMA seed path are
  present with expected roots (6/6);
  the power-manager category is also pinned (1/1), now `INFO` as a transfer
  qualified by the synchronized cause toggle, while path presence does not
  prove the data hold interval. Four SoC CDC guidance probes pin
  recommendations for the two SPI passthrough paths, the `spi_device` TX FIFO
  pointer (`Ac_cdc08`), and the power-manager qualified transfer (4/4),
  without certifying safety. HMAC has three checked
  connectivity paths (3/3), including two runtime FIFO mux influences, and
  two selected absent-path probes (2/2). Six SoC EDN packed-array lanes, two AES
  SubBytes-to-ShiftRows share paths, and five generated AES PRNG seed lanes
  are checked for exact direct bit ranges (13/13); the seven AES paths are
  also checked in the standalone AES report (7/7).
  Two OTP response-valid sources are checked as possible dynamic-index paths,
  bringing the bounded SoC connectivity references to 10/10. The AES
  `crypt_q` feedback through sparse-signal checking to `crypt_d` adds one
  transitive approximate reference; with the five PRNG lanes, the current
  SoC connectivity total is 30/30 after adding an I2C FIFO-valid control
  path, three packed-field forwarding paths, two KMAC runtime app-data
  candidates, a preserved alert-handler constant-index route, Flash/USB
  runtime packed-vector candidates, a KeyMgr selector-to-input-port path,
  and four source-checked clock/reset, Ibex, and PLIC packed-field paths.
  Seven manually checked SoC absent-path probes (and two standalone AES probes)
  also pass; the evaluator requires both endpoints to occur elsewhere in the
  report. Two new probes keep separate KMAC and entropy-source SHA3 controls
  from being joined through a shared enum constant. A separate benchmark-only
  period projection from the pinned ASIC
  SDC gives all four base-clock domains their expected `period_ns` values
  (4/4), and 157/244 SoC crossings a reported 4750 ns timing basis while
  preserving every structural classification; the power-manager path and
  projected root names match 1/1. It does not establish the divided IO
  capture period or data hold time. These selected examples do not measure
  whole-design precision.
  Separately, the older topology-only domain-pair
  probes show 0/6 local and 2/6 root-provenance pairs; their four absent pairs
  are not established false negatives. Seventy-three of 244 crossing records
  involve an `auto_port_*` domain, and 23/244 lack at least one root label;
  some are mode-dependent SPI/JTAG mux clocks and must not be assigned a root
  by name alone. Mixed constant packed/unpacked mapping adds 215 exact SoC
  range rows before 53 redundant full-width coarse direct rows are removed,
  and reduces reported bit-flow gaps by 1,492 relative to that older local
  binary. Indexed generated-bank part-selects then add 45 direct SoC rows and
  reduce recorded gaps by another 802; five AES PRNG lanes are manually
  adjudicated in both hierarchies. Other new rows remain unlabeled.
  A deterministic four-stratum sample of 20 SoC connection rows now has 20
  source-backed confirmations and zero contradictions or unresolved rows. The
  selected 20 IDs remained unchanged when 53 constant-derived approximate
  SoC rows were removed. Subsequently, simple module-port bit-flow added
  8,661 ranged rows (4,714 direct, 3,947 approximate) without removing a
  previous row. That first through-module report had 28,010 connections
  (13,406 direct, 14,604 approximate). A later audit found that same-scope
  clocked D/Q aliases inflated the coarse connection population. Removing
  those aliases and adding runtime ternary-selector control dependencies
  initially left 24,095 SoC connections (13,407 direct, 10,688 approximate),
  with 27,175 recorded bit-flow gaps. Flattening packed-struct array fields
  through ordinary module ports then raised the SoC report to 31,697
  connections (20,135 direct, 11,562 approximate) and reduced recorded
  bit-flow gaps to 26,195. Bounded runtime packed-struct array reads add
  20 ranged approximate KMAC app-source rows without removing older rows;
  the report at that step had 31,717 connections (20,135 direct, 11,582
  approximate) and 26,179 recorded gaps. Bounded assignment-RHS runtime reads
  of bare packed vectors add 37 approximate ranged rows with no removals;
  the current report
  then had 31,754 connections (20,135 direct, 11,619 approximate) and 25,841
  recorded gaps. Input-port runtime selectors add one coarse KeyMgr control
  relation without changing the gap count; the next report had 31,755
  connections (20,135 direct, 11,620 approximate). Plain packed-struct field
  flow through whole-struct ports then raises the current report to 97,002
  rows (64,841 direct, 32,161 approximate), with the same 25,841 gap count.
  Eight new sample rows were checked against pinned RTL; the 20-row sample
  has zero contradictions or unresolved rows. These selected
  checks do not establish whole-design precision. The
  subsequent constant packed-field slice fix adds 215 rows without removals,
  bringing the report to 97,217 (64,879 direct, 32,338 approximate). Four
  source-backed exact-lane references and two approximate TL-address
  references bring positive gates to 36/36. The
  sampled 20 IDs remain unchanged and confirmed under the new population
  hash. The earlier binary-only classification of 16 correlated SPI Host CSID
  rows as false positives is withdrawn: the guarded binary output is zero,
  but X/Z inputs can propagate X. These structural paths remain approximate.
  The constant-arm promotion fix subsequently adds 333 approximate rows
  without removing earlier rows, for 97,550 connections and 25,545 gaps.
  The same 20 sampled IDs remain confirmed; 39/39 selected positive and 7/7
  negative gates pass. Treating net declaration assignments as continuous
  then adds 176 direct PWM register-to-synchronizer rows with no removals,
  for 97,726 connections; two exact-range references bring positive gates to
  41/41 ([snapshot](benchmarks/opentitan-2026-11-30.md)). Most report rows are not individually adjudicated. The
  lockstep buffer bit index was independently checked by summing 30 operand
  widths. The evaluator gates annotation freshness and contradictions;
  the sample is too small and correlated to estimate whole-SoC precision or
  recall. A separate elaborated-AST oracle finds 358/358 direct scalar or
  whole-width one-dimensional vector sibling-port paths (up to 4,096 bits)
  across seven selected SoC IP scopes, with an explicit expected-pair manifest
  and pinned frame hash.
  Three paths cross one uniquely driven direct continuous alias; the other
  355 share a named net. The probe checks path presence, not vector bit
  correspondence. A separate four-hop direct module-copy oracle finds 16/16
  `direct` pass-through paths across three selected SoC scopes, with its own
  pinned expected-pair hash. A separate I2C continuous-ternary control frame
  finds six source-derived one-bit selector paths, all as range-free
  `approximate` rows, and pins a third expected-pair hash. These probes exclude
  sliced or converted buses, procedural glue, interfaces, and other scopes;
  whole-design recall remains unmeasured. The
  [2026-09-26 snapshot](benchmarks/opentitan-2026-09-26.md) preserves the
  earlier baseline before direct clock-alias propagation.

See [`README.md`](../README.md) for current user-facing limits and
[`docs/design/feature-roadmap.md`](design/feature-roadmap.md) for planned work.

### Floating child inputs

Default connectivity analysis reports `UNDRIVEN_INPUT` when a child input
reads a parent wire or variable with no driver, including implicit nets and
expressions over floating signals. The diagnostic names the child port and
points to the source declaration. Driver lookup follows elaborated instances
and resolves modport assignments. It operates at signal granularity; a write
to part of a bus counts as a driver for that signal.

CDC follows drivers declared in generate scopes, including hierarchical data
and clock references from an enclosing scope. Generated instance paths use
the elaborated block label and index, e.g. `g_for[0]`.

Interface-body identity assignments connect member ports directly. Operators
in continuous assignments and combinational blocks yield approximate
operand dependencies. An undriven interface member has no such path.
Reconvergent operands produce one unranged connection per endpoint pair.

Bundled-data capture qualifiers can use a direct hierarchical synchronizer
stage, an identity function or task, or a copy in a provably nonempty loop.
A primary-input mask can restrict a synchronized enable. An OR bypass,
first-stage enable or unresolved subroutine remains unqualified.

With an SDC loaded, `Setup_port01` tracks data and control reads by
elaborated symbol, including through function bodies, hierarchical names
and interface modports. It reports each unconstrained top input once.

The fast-to-slow pulse rule recognizes a scalar register whose next source
clock must clear an asserted bit, including `p <= request & ~p`.
Enable-held levels, XOR toggles and later overriding writes are distinguished
from this one-cycle case.

Fixed unpacked arrays now preserve element order across module ports, including
nested dimensions, assignment patterns and constant element selections.
Positional flow through ordered blocking assignments excludes bits that a
later statement overwrites on every path.

SDC `set_case_analysis 0|1` accepts an exact scalar input from `get_ports`
or a precisely named instance input from `get_pins`. CDC uses the specified
value to follow recognized clock muxes and open gates. Conflicting,
unresolved or ambiguous constraints do not select a clock.

The `input_with_var` and `output_with_var` style checks intentionally
include non-ANSI port declarations. They check the explicit keyword on
the port declaration in all supplied source files. A separately declared
variable can therefore receive a style finding. The diagnostic describes
the spelling and does not infer a net type.

### Interpreting clock domains and capture qualifiers

Shared port clocks take the first consumer's path as their displayed name.
The OTP KDI qualifier check establishes a structural capture condition.
Its source must still hold the data through acknowledgement. Ternary and
case alternatives may select opposite levels of the synchronized stage in
different phases. XOR with a local flop alone cannot prove that property.

The [fault-injection catalogs](../tests/fault_injection/README.md) ship with
the repository. CI compares each mutant with its control using the built
CLI, including explicit rule checks for the additional backlog cases.
