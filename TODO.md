# TODO: usage-review fixes

This file records the state of the `usage-review-fixes` branch on 2026-12-11
and the work left before it is done. Delete it when the list is empty.

## Where it stands

- Waves 1-3 fixed the findings of the 2026-12-09 usage review. They are
  merged at d6d38bb, where the full ctest passed 926 of 926.
- On 2026-12-11, a re-review of d6d38bb in four groups re-ran every original
  finding and looked for new problems:

  | Group | Scope | Original findings | New problems |
  |---|---|---|---|
  | A | root help, input frontend, all mode | 53 of 55 fixed, 1 partial, 1 now documented | 1 high, 3 low |
  | B | conn, reports and schemas | 34 of 36 fixed, 1 partial, 1 not fixed | 1 high, 3 medium, 5 low |
  | C | cdc | 18 of 19 fixed, 1 now documented | 2 high, 4 medium, 3 low |
  | D | metrics, install, integrations | metrics 23 fixed; install 12 fixed, 4 now documented, 2 partial; integrations 14 fixed | 1 high, 2 medium, 3 low |

- Wave 4 was meant to fix those problems in six lanes, but it stopped early.
  Only `rr-conn` had made edits. They are saved on branch `usage-fix/rr-conn`
  as WIP commit f5cde94, which has not been built.

How the ids work:
- A-D are the re-review groups.
- NEW-n and Nn number the new problems a group found.
- root-, rs- and inst- ids are findings from the original review.

## Rules for continuing

- Commit or merge into this branch only after `make build && make test`
  prints `100% tests passed`.
- Write commit messages in the Lore format described in AGENTS.md.
- Exit codes:
  - 255 is a tool, usage, input or I/O error, in every mode.
  - Finding counts cap at 254.
  - metrics exits 2 on a regression.
- Push this branch only. Never push to main.

## 1. Wave 4: fix the re-review problems

Fix every high and medium problem, and a low one when it is cheap. Each lane
gets its own branch, `usage-fix/rr-<lane>`, cut from d6d38bb.

On 2026-12-11 the high-severity repros below were re-run on d6d38bb and
still failed. The other items come from the re-review reports.

### rr-conn: widths and the diff gate (WIP f5cde94 on `usage-fix/rr-conn`)

- [ ] **A NEW-1 (high)**: a net narrower than both ports reads as a full alias.
  In the design below, conn reports `top_a.u_s.o_data[7:0] -> top_a.u_k.i_data[7:0]`
  as `direct`, with no issues, and exits 0. Real hardware drops 4 bits and
  ties `i_data[7:4]` to 0. The README's width rules and the schema's `direct`
  both say otherwise.

  ```systemverilog
  module src8(output logic [7:0] o_data); assign o_data = 8'hAB; endmodule
  module snk8(input logic [7:0] i_data); endmodule
  module top_a; logic [3:0] n; src8 u_s(.o_data(n)); snk8 u_k(.i_data(n)); endmodule
  ```

  `svlens conn w4.sv --top top_a -o out` exits 0. It should report an ERROR
  truncation.

  WIP f5cde94 adds `Connection::narrowing` and the WidthChecker ERROR. Still
  missing: a build, a unit test and golden, and the narrowing in the JSON and
  markdown reports and the schema docs.
- [ ] If cheap: a related case is also reported OK although `i_data[7:4]` is
  left undriven.

  ```systemverilog
  module src4(output logic [3:0] o_data); assign o_data = 4'hA; endmodule
  module top_e; logic [7:0] n; src4 u_s(.o_data(n[3:0])); snk8 u_k(.i_data(n)); endmodule
  ```
- [ ] **B N1 (high)**: the CI diff gate misses a width change. In the baseline,
  `wtop` connects an 8-bit output to a 16-bit input, which is a WARN
  zero-extension. If the output and `x` grow to 32 bits, the connection
  becomes an ERROR truncation, yet the gate prints "Diff: no connectivity or
  issue changes" and exits 0.

  ```systemverilog
  module p(output logic [7:0] o_x); assign o_x = 8'h5; endmodule    // new: [31:0]
  module c(input logic [15:0] i_x, output logic o_z); assign o_z = ^i_x; endmodule
  module wtop(output logic o_z);
    logic [7:0] x;                                                  // new: [31:0]
    p u_p(.o_x(x));
    c u_c(.i_x(x), .o_z(o_z));
  endmodule
  ```

  ```sh
  svlens conn old/w.sv --top wtop -o base       # 1 WARN, exit 1
  svlens conn new/w.sv --top wtop -o cur --diff base/connect_report.json \
      --fail-on none --fail-on-diff             # exit 0: bug
  ```

  The cause is in `src/GraphDiff.cpp:17-31`. `stripWidth` drops widths, and
  issues match on type, rule_id, port, source and dest only, ignoring severity
  and detail. The gate is documented in `docs/waiver-baselines.md` ("Mature
  CI gate").

### rr-conn2: other conn problems

- [ ] B N3 (medium): `--trace` fan-out follows every output of each instance
  it reaches. From `u_src.o_a` it lists `u_mid.o_b2 -> u_sb.i_x`, although
  `o_b2 = i_b` does not depend on that input. The indentation also shows the
  wrong parent. The code is `TraceEngine::traceFanOut`.
- [ ] B N2 (medium): an `--expect` forbidden rule whose pattern matches no
  port passes silently. A typo such as `o_adr` gives exit 1 instead of 2, with
  no warning.
- [ ] B N4 (medium): the `--check-synth` help (`src/ConnRunner.cpp:44`) says
  "(ERROR-gating)". In fact an ordinary `always_comb` latch is a WARN, and
  `tests/fixtures/latch_incomplete_comb.sv` with `--fail-on error` exits 0.
  Only register-file latches are ERRORs. Document this split in the help and
  the README.
- [ ] B rs-07 (partial): built-in style rules have no `rule_id`, so SARIF
  lists them all as one rule, `CONN/CONVENTION`. Convention findings do have a
  file and line now.
- [ ] B N5 (low): `require_sized_literals` misses literals in nonblocking
  assignments such as `b_q <= a_i + 4`. The check is `isInRtlContext` in
  `src/StyleSyntaxScanner.cpp:81-109`.
- [ ] B N6 (low): conn never warns about unused waivers or lists them (for
  example, the pattern `soc_top.u_nothing.*`). cdc does both.
- [ ] B N8 (low): instance-naming convention issues have no file or line, as
  in `CONVENTION itop.core0`.
- [ ] B N9 (low): the coupling summary prints both directions of one pair with
  `↔` and says "1 signals".

### rr-cdcname: generate scopes and clock names

- [ ] **C (high)**: names collide across generate loops. Report paths reduce
  generate-for blocks to `top.genblkN.<name>`, so when two loops each declare
  a local `r`, both become one node. In the design below, the report shows a
  false `VIOLATION-1: clk_b -> clk_a` (Ac_cdc01) and exits 1.

  ```systemverilog
  module fv_top(input logic clk_a, clk_b, da, db, output logic oa, ob);
    logic [0:0] wa, wb;
    for (genvar i = 0; i < 1; i++) begin : g_a
      logic r; always_ff @(posedge clk_a) r <= da; assign wa[i] = r;
    end
    for (genvar i = 0; i < 1; i++) begin : g_b
      logic r; always_ff @(posedge clk_b) r <= db; assign wb[i] = r;
    end
    always_ff @(posedge clk_a) oa <= wa[0];   // same domain, no crossing
    always_ff @(posedge clk_b) ob <= wb[0];   // same domain, no crossing
  endmodule
  ```

  The collision can also hide a crossing. Suppose a loop `g_src` on `clk_a`
  feeds a loop `g_dst` on `clk_b` through a module-scope wire, and both
  declare a local `r`. The real crossing is missed and the run exits 0. With
  distinct local names, both cases are right.
- [ ] C (medium): report paths name generate scopes that do not exist.
  `g_ch[0].src` becomes `genblk0.src`, and a top-level port `q[0]` becomes
  `gen_top.genblk0.q`. This is undocumented and probably shares the cause
  above.
- [ ] C (medium): the clock-naming advice contradicts itself. `aclk`, `pclk`,
  `wclk`, `rclk` and `clka` get "non-standard clock naming ... Use *clk*". The
  name alone also switches the relationship to `inferred_asynchronous`, which
  is undocumented.
- [ ] C (low): a divided clock domain is named `clk_div2_div2`.
- [ ] C (low): all crossing categories share one id counter, so the only
  violation in a report can be `VIOLATION-3`.
- [ ] C (low): the waived line in the markdown report reads "was VIOLATION
  VIOLATION-1".

### rr-cdcsync: synchronizer recognition

- [ ] **C (high)**: binary counters pass as Johnson counters. An even-width
  (at least 4 bits) counter or accumulator that is synchronized bit by bit is
  reported as INFO `johnson_counter` and passes `--strict`. The same counter
  synchronized as a vector is a CAUTION (`Ac_cdc04`).
  `SyncVerifier::detectJohnsonCounter` (`src/cdc/sync_verifier.cpp:1111`)
  never checks for a twisted ring.

  ```systemverilog
  module cnt8_top(input logic clk_a, clk_b, inc, output logic [7:0] q);
    logic [7:0] wr_count, s1, s2;
    always_ff @(posedge clk_a) wr_count <= wr_count + 8'd1;
    for (genvar i = 0; i < 8; i++) begin : g_bit
      always_ff @(posedge clk_b) begin s1[i] <= wr_count[i]; s2[i] <= s1[i]; end
    end
    assign q = s2;
  endmodule
  ```

  `svlens cdc n8.sv --top cnt8_top --strict -o out` exits 0.
- [ ] C (medium): the gray-code and async-FIFO labels come from names alone,
  and the encoding is never checked. On
  `tests/cdc/basic/24_genfor_module_sync.sv`, which is a plain bus, the report
  shows `Ac_cdc04` "without gray code" next to "Async FIFO gray-coded pointer
  synchronizer detected".
- [ ] C (medium): synced-enable data capture always fails. The cases
  `if (v_s2) dout <= data_a`, its ternary form, and bundled req/ack data are
  all `Ac_cdc01` VIOLATIONs. `mux_sync` is found only when the data is already
  double-flopped. The advice then recommends a bundled-data handshake, which
  is what the design already uses.

### rr-metrics: baseline gate

- [ ] **D N1 (high)**: the baseline gate ignores `--max-depth` and
  `--max-for-unroll`. When a run uses a different value than the baseline, a
  regression reads as an improvement and the run exits 0. The report's
  `options` records only `roots` and `topk`, although the schema calls
  `options` "run options a baseline must share". To reproduce:
  - Use `tests/sv/metrics/simple_cone.sv` as the new design.
  - Make `old.sv`, a copy with `assign z = a & b;`.

  ```sh
  svlens metrics old.sv --top simple_cone -o base
  svlens metrics simple_cone.sv --top simple_cone --baseline base/metrics_report.json \
      --fail-on-regression -o cur                  # exit 2, correct
  svlens metrics simple_cone.sv --top simple_cone --baseline base/metrics_report.json \
      --fail-on-regression --max-depth 1 -o cur    # exit 0: bug
  ```

  `--max-for-unroll 2` checked against a default-run baseline gives the same
  result.
- [ ] D N2 (medium): a root that turns approximate counts as an improvement.
  - Baseline: `assign y = a + b;`.
  - New design: `always_latch if (c[0]) y = a*b + a*c + b*c;`.
  - Result: exit 0, "1 improvements" and `approximate: true`, with no
    warning.
- [ ] D N4 (low): with `metrics --format all`, when the markdown write fails
  (exit 255), this run's `metrics_report.json` is left behind.
- [ ] D N5 (low): a stale or foreign baseline is compared with no warning.
  Examples are one from tool_version 0.3.7 or report version 1.0, or one made
  with another `--top`.

### rr-cli: CLI wording, docs, Python API, packaging

- [ ] A root-19 (partial): `svlens help cdc` has no `Docs:` block, although
  the conn, metrics and all help do.
- [ ] A NEW-2 (low): an out-of-range number gets the wrong reason.
  `metrics --topk 99999999999` says "requires a whole number >= 1, got
  '99999999999'". `conn --depth` and `all --metrics-max-for-unroll` do the
  same. The exit code, 255, is right.
- [ ] A NEW-3 (low): each mode words an invalid `--format` value differently:

  | Mode | Message |
  |---|---|
  | conn | `invalid --format 'bogus' (use json\|md\|...)` |
  | cdc | `(expected md, json, ..., or all)` |
  | metrics | `--format must be one of: json, md, all (got 'bogus')` |

  `--sync-stages abc` says "requires an integer value" without showing the
  value. `docs/cli-help.md` claims one wording everywhere.
- [ ] A NEW-4 (low): the filelist hints for paths with blanks are wrong or
  missing:
  - The line `my dir/spc.sv ytop.sv` gets a hint to quote the whole line,
    which also fails.
  - `+incdir+lib my dir/spc.sv` gets no hint. `docs/cli-help.md:296-298`
    promises one when the directory that holds the blank exists.
- [ ] D N3 (medium): the Python API deletes the user's `--baseline` file when
  it is inside `output_dir`, then fails with "cannot open file" (the CLI exits
  2). `all_modes` with `--metrics-baseline <output_dir>/metrics/metrics_report.json`
  does the same.
- [ ] D N6 (low): `scripts/report_convert.py --format pr-comment` gets the
  counts wrong:
  - With no findings, it prints "0 findings; showing the first 0." and an
    empty table.
  - With one finding, it prints "1 findings".
- [ ] B rs-16 (not fixed): `cdc_report.json` and `svlens_summary.json` have
  no `version`. `connect_report.json` is still "1.0" and has no
  `tool_version`, although its contract changed: it added `waived_issues` and
  `diff`, and `port` is now `<file>:<line>`.
- [ ] B N7 (low): the schema docs say paths are relative "when below" the run
  directory (`docs/schema/connect_report.md:7-8` and
  `docs/schema/cdc_report.md:249-250`). Files outside that directory still
  come out as `../../` paths, because `relativeToCwd` in
  `src/JsonReport.cpp:41-46` uses `fs::relative`.
- [ ] D inst-03 (partial): `docs/release.md` does not say how to cut a
  release. It also does not say that `docs/releases/<tag>.md` must exist
  before tagging, which `release.yml` needs.
- [ ] D inst-14 (partial): `find_package(slang QUIET)` at `CMakeLists.txt:10`
  names no version. Only `scripts/setup-deps.sh` checks it.

## 2. After the lanes

- [ ] Merge the lanes into this branch with `--no-ff`, in this order: rr-conn,
  rr-conn2, rr-cdcname, rr-cdcsync, rr-metrics, rr-cli. Build, run the full
  ctest (100%), and commit.
- [ ] Re-review the fix diff (`git diff d6d38bb..HEAD`) with fresh reviewers,
  not the fixers, and re-check each fixed item. Fix what they confirm, run
  the full ctest (100%), and commit.
- [ ] Update `docs/releases/v0.4.0.md` and `docs/svlens-status.md` with the
  fixed items and the test count.
- [ ] Push this branch.

## 3. Checks not run, and limits to decide on

- [ ] Rerun the OpenTitan benchmark, UBSan and ASan on the wave-3 cdc and
  metrics changes. On real designs, cdc classifications and exit codes can
  move either way. Metrics baselines of interface- or task-heavy designs can
  report regressions (exit 2) until they are regenerated.
- [ ] Try the install paths the re-review skipped:
  - a fresh build from a clean checkout
  - `brew install`
  - `pip install`
  - Docker
  - relative-prefix and DESTDIR installs
- [ ] Confirm the help wording the wave-3 integrator changed in
  `src/CdcRunner.cpp` (`--sync-cell`) and `src/MetricsCli.h` (commit 374dc71).
- [ ] `Ac_cdc05` has two meanings: a capture flop that also feeds other flops
  (CAUTION), and a run-time clock-mux glitch. `--no-check-clock-mux` is
  described only for the mux meaning.
- [ ] Inline cdc waivers (`// svlens: waive ...`) put an empty id, reason and
  owner in the report. This is documented in `docs/waiver-baselines.md`.
- [ ] cdc does not mark logic inside the capturing `always_ff` as
  combinational. It also does not follow a function body that reads module
  signals directly.
- [ ] Which metrics calls lose inlining after the 524288 design-wide budget
  depends on visit order.

The following behaviors are documented on purpose. Change them only by
decision:
- Filelist and slang option errors add a second line: "invalid compiler
  option (slang's error is shown above)".
- Slang option problems are reported last, while compiling, and possibly
  several at once.
- A hint line can come before the error line it belongs to.
- `svlens all` reports an unknown prefixed option in an extended form.
- The convention-regex ReDoS check is a heuristic. It accepts `.*a.*a.*a`,
  `(_a*a*)+` and `(_[a-z]+[a-z0-9]*)*`, and it refuses the safe
  `(_[a-z]+|_[0-9]+)*`.
