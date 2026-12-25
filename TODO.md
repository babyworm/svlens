# TODO: usage-review fixes

This file records what is left from the usage reviews after the follow-up
branch `usage-fix/review-followups` (2026-12-17, on top of svlens 0.5.3).
Delete it when the list is empty.

## Where it stands

- The wave-4 work reached main through PR #16 (svlens 0.4.1). The 0.5.x
  work on main fixed most of the cdc items this file listed: P2 (name
  heuristic), P3 (enable from another domain), P4 (instance arrays), P5
  (duplicate per-bit VIOLATIONs), the first-stage-of-a-top-input and
  different-reset gray cases, renamed clock ports (`clk_esc_i`, ibex `clk`),
  divider domain names, the generate-block divider's Ac_cdc09, logic inside
  the capturing `always_ff` (now Ac_cdc02), and the gated-branch policy
  (842c2b6: verified gated branches are INFO `gated`). Each was re-run on
  6d543e1 with the reviewers' repro designs.
- `usage-fix/review-followups` fixes what was still open:
  - cdc: a generate scope that writes part of a variable now sees
    crossings into the bits other scopes write (ge4, also through module
    assigns), and a call reads what the called function or task body reads
    from outside it, resolved where the subroutine is declared (constant
    actuals fix indices; each task output reads only what reaches it);
    task output arguments are writes. Before, `q <= f()` with `f` returning
    a clk_a signal exited 0.
  - cdc crashes: `--extended-checks` segfaulted on a function call or a
    system function (`$time`) in a clock or level expression, also on main.
    Clock-level evaluation bound the design root's missing parent scope,
    undefined behaviour that UBSan reported in five suites, also on main.
  - cdc speed: reading generate-written bits and synchronizing one wide bus
    bit by bit were quadratic; 32000 bits now take 4.3 s and 3.7 s instead
    of 13.2 s and 35.6 s, with byte-identical reports.
  - metrics: baseline warnings are kept in the JSON (`baseline_diff.warnings`,
    report version 1.3) and markdown reports.
  - packaging: CMake uses the first slang 10.0 or newer on the search path,
    also behind an older slang.
  - docs: `--no-check-clock-mux` turns off only the clock-mux use of
    `Ac_cdc05`, not the capture fan-out CAUTION.
- An independent review of the branch found false VIOLATIONs in the first
  version of the body reads (an index formal bound to a genvar gave N^2
  findings; task outputs read every input); they were fixed and re-checked.
  A second review before the merge found that an inout argument's incoming
  value was lost (`t = a_q; inv(t); q <= t;` exited 0, a VIOLATION on
  main); it is read again (`task_inout_read`).
- Full ctest 1006/1006 at 89918c9, also in UBSan and ASan builds (ASan with
  slang built without mimalloc), with no sanitizer reports. OpenTitan: every
  gate passes; top_earlgrey cdc VIOLATION / CAUTION / INFO = 10045 / 918 /
  171605, exit 254, crossings identical to main.

## Rules for continuing

- Commit or merge into this branch only after `make build && make test`
  prints `100% tests passed`.
- Write commit messages in the Lore format described in AGENTS.md.
- Exit codes:
  - 255 is a tool, usage, input or I/O error, in every mode.
  - Finding counts cap at 254.
  - metrics exits 2 on a regression.
- Push this branch only. Never push to main.
- CI's format-check runs clang-format-diff on the lines a push changes.
  Check them before pushing: `git diff -U0 <base> -- <files> |
  clang-format-diff -p1 -style=file` (clang-format 18; `pip install
  clang-format==18.1.8` in a venv works when apt is not available).
- Parallel lanes in separate worktrees must not use `git stash`:
  `refs/stash` is shared by every worktree, and one lane's pop takes
  another lane's stash.

## 1. Open analysis limits

cdc (each is documented where noted):
- [ ] A function called through another instance's hierarchical name
  (`u_a.rd()`) is not followed; its crossing is missed.
- [ ] Bodies of package, class and interface subroutines are not followed.
- [ ] A crossing through a variable of a package or `$unit`, a signal that a nested
  module writes in the module around it, a `ref` port or, out of a child, an
  `inout` port that stands for an expression is missed (exit 0).
- [ ] A first synchronizer stage that leaves the `--top` module through an interface
  port is not reported as read (exit 0).
- [ ] With `--ignore-unknown-modules`, cdc misses a second reader of the first
  stage if it is a pin of an undefined module (`vendor_ip u(.x(s1));`). The
  crossing can stay INFO `two_ff` (exit 0) even with `--extended-checks`,
  which adds an INFO `Setup_blackbox` for the instance (see `docs/cli-help.md`).
- [ ] The search for a synchronized enable (`mux_sync`) reads the conditions of the
  loads. A hold after a load (`if (en) q <= data; if (pin) q <= q;`) or in a net
  (`q_d = pin ? data : q;`) is not among them, so `pin` can be unsynchronized without
  a finding. So can one that enables or clears a register in such a condition.
- [ ] A long block that computes in its variables, such as about 400 steps of a 32-bit
  CRC that is not in a loop, ends the tracking of their values (`MaxWork`). A
  synchronizer that passes a variable of that block is then a VIOLATION, and a payload
  that an `if` in the block reads can be a CAUTION `Ac_cdc15` instead of one.
- [ ] A synchronizer made of sequential UDPs stays a VIOLATION. So do crossings
  of a divided clock, a `prim_sync_reqack` or an async FIFO if their always blocks
  are in generate blocks. Stricter, not missed.
- [ ] Two lanes of a shift register written in a loop (`for (...) s[i] <= i == 0
  ? {a, a} : s[i-1];`) copy the same source without an `Ac_cdc03` caution. So do
  lanes that a function or a sign extension fills from one bit (`s <= $signed(a)`).
  With `{b, a}` such a loop gets this caution although the two signals do not meet.
- [ ] Reconvergence behind a shift register that a loop writes (`s[i] <= s[i-1];`) is
  not searched if it has an enable, or if something reads a stage before its last; the
  `rationale` of its crossing then says `Incomplete reconvergence analysis`. Written as
  a concatenation or with a register for each stage it is searched. One shift register
  for each bit of a bus (`s[i] <= {s[i][0], g[i]};`) gets no `Bus_coherency` caution if
  it has an enable. The XOR of two stages of a shift register (`s[2] ^ s[1]`) gets no
  `Ac_cdc14` caution.
- [ ] A shift register whose bits a generate loop writes in one always block each,
  or an array of packed structs whose first entry is written in part, counts two
  stages at most. One in a packed struct counts none if its stages are the bits of
  one member, or if a concatenation shifts a struct with a member of two bits or
  more. Blocks in different generate scopes that write parts of one array in loops
  share a path, so their crossings stay VIOLATIONs. Stricter, not missed.
- [ ] Two forms of a synchronizer whose next value has a name of its own count no
  stage: a shift register that is a part of a variable (`s[i] <= s_d[i];` in a generate
  loop), and registers for each stage that an `always_comb` clears or holds
  (`if (clear) s2_d = 0;`). Stricter, not missed.
- [ ] A second stage that holds its value through a temporary in `always_ff`
  (`n = s2; if (en) n = s1; s2 <= n;`) stays a VIOLATION. The direct
  `if (en) s2 <= s1;` counts as a stage.
- [ ] A shift register can stay a VIOLATION if an `always_ff` builds its next
  value in a struct with two-bit fields (`n.m = a; n.s = r.m; r <= n;`) or
  fills a two-dimensional module variable with separate assignments to
  each bit (`n[1][0] = r[0][0]; n[1][1] = r[0][1];`). So can a generate loop
  with one `always_ff` per lane that copies each stage through a temporary
  (`m = r[i][0]; r[i][1] <= m;`).
- [ ] A crossing into a flat shift register (`s <= {s[3:0], a};`) stays a VIOLATION
  if a flop takes the last word by the index of a loop (`t[i] <= s[4+i];`) or by a
  shift (`t <= s >> 4;`). A slice or a net does not have this effect. A pointer
  synchronizer written as `(s << 3) | p` is a CAUTION `Ac_cdc02`, and the storage of
  its async FIFO stays a VIOLATION. Stricter, not missed.
- [ ] A clear or an enable as a `?:` makes a register no stage (`s1 <= rst ? 1'b0 : a;`,
  `s2 <= en ? s1 : s2;`). With an `if` it is one, and so is a shift register in a
  vector (`s <= rst ? '0 : {s[0], a};`). Stricter, not missed.
- [ ] If two assignments of a block load the same bit, no bit of their targets is a copy:
  `s[0]` is no stage in `s[1:0] <= m; if (c) s[1] <= k;`, and `m[1]` is none in
  `m[1:0] <= {m[0], 1'b0}; m[0] <= a;` if `m` has more bits. Nor is a flop that reads
  `r[0].v` if a loop loads the field of other rows with something else (`r[0].v <= a;`
  and `for (int i = 1; i < 3; i++) r[i].v <= k;`). Stricter, not missed.
- [ ] One statement that writes several flops, `{s, m} <= {f, g, g ^ h};`, has logic at
  `g` for all of them, so it makes `s` no copy of `{f, g}`. A compound assignment to
  a concatenation (`{f, c} >>= 1;`) is no copy, either. Stricter, not missed.
- [ ] The storage of an async FIFO stays a VIOLATION beside an unpacked array that
  synchronizes something else than a crossing, such as a reset, as it can be a second
  memory. Stricter, not missed.
- [ ] A task body that writes a module variable or a flop directly
  (`task t(); q <= a;`) is not modelled as its driver.
- [ ] `--emit-sva` writes no assertion for a synchronizer stage written by a
  task (the inline form gets one).
- [ ] A `disable` (and likely a `wait`) in a task body is not a condition:
  `if (en) disable blk; o = a;` writes o with a alone, so a crossing from
  the flop driving en is missed (exit 0). Main misses it too, since it did
  not treat task outputs as writes.
- [ ] Task outputs written in loops, by partial or compound assignment or by
  nested calls read every argument, and a `return` inside a branch or loop
  makes the whole body do so; comb drivers and `--extended-checks` read the
  union of those reads. This over-reports rather than misses.
- [ ] The payload hold check (`hold_check`) leaves 2,775 of 2,799 rows of a
  top_earlgrey run `unproven` and finds that no payload bit reaches the others.
  Runs of single blocks decide 130 rows and find 67 more that no payload bit
  reaches ([numbers](docs/benchmarks/payload-hold-2026-12-23.md#opentitan-blocks)).
  More effort does not help: the bus logic of the chip is in the cone of every
  control. The search would have to replace such logic by free values and
  expand it on demand, as it does with registers. Other limits are in
  `docs/schema/cdc_report.md#payload-hold`.
- [ ] `set_input_delay -clock` in SDC is ignored with a warning, so it gives an
  input port no clock domain. The other open CDC tools that were compared use it
  or accept it as a no-op.
- [ ] A two-source logic function at a synchronizer input (`return a ^ b`)
  is a VIOLATION; the inline form is CAUTION Ac_cdc02. Stricter, not missed.
- [ ] A `case` with a constant selector reads every arm, inline (`case
  (SEL)` on a localparam) and in a task called with a constant: the arms
  not taken can give false VIOLATIONs. An `if` chain with a constant
  condition reads only the branch taken.
- [ ] Designs with many calls to large functions cost more than on main,
  linearly (2000 calls of a 400-statement function: 0.09 s -> 0.6 s).
- [ ] (benchmark) 1,413 top_earlgrey VIOLATIONs join domains with the same
  root label: `clk_io_div4_peri` with `clk_io_peri` and `clk_io_div2_peri`
  (666 each), and `clkmgr_aon_clocks.clk_io_div4_powerup` with the io
  branches. These are divided branches of `clk_io_i` reported as
  asynchronous, for example spi_host register `qe` into the
  `u_cmd_cdc` reqack destination FSM. Decide whether divided clkmgr
  branches should be related, or confirm the findings.
- [ ] (benchmark) Root pair probes find 3 of 6: `clk_main_i`<->`clk_usb_i`
  and `clk_aon_i` -> `clk_main_i` have no crossing. Probes are not gates.

## 2. Policy choices and documented behavior

- [ ] Inline cdc waivers (`// svlens: waive ...`) put an empty id, reason and
  owner in the report. This is documented in `docs/waiver-baselines.md`.
- [ ] Which metrics calls lose inlining after the 524288 design-wide budget
  depends on visit order.
- [ ] metrics report version 1.3 makes every baseline written by svlens
  0.4.0-0.5.3 (version 1.2) print and record the "another version, cone rules
  can change" warning, although 1.3 only adds `baseline_diff.warnings`.
- **D N4 kept as is**: when a later report write fails (exit 255), every
  mode keeps the reports it already wrote. Change only by decision, in all
  modes at once.
- A module-level variable written in a generate loop is reported per writing
  scope (`gen_top.g_ch[0].q`), a path that is not a declaration. Keying it by
  its declaration would merge the loop entries again.

Known limits that are safe (a real crossing still fails) and documented:
- The mux_sync pattern does not match when a load-condition term is a net or a
  port, a synchronous reset input included, a field of a struct that no
  assignment writes as a whole, or a bit of a vector other than a shift register
  with one-bit stages. The payload hold check then has to prove the capture, and
  a proof that depends on an unsettled port keeps the VIOLATION. OpenTitan
  `pinmux_wkup` keeps 24: its RTL relies on software, and the check shows a
  register write that breaks the hold.
- A copy of the request is no enable either if a loop copies it between unpacked
  structs, or if one register takes it from two stages of its chain
  (`w <= {v[0], req_q2}; v <= w;`).
- The gray check accepts only a counter of the same domain that stays or goes up
  by one, except in a reset. A pointer that other logic can clear keeps its
  CAUTION, as in PULP's `cdc_fifo_gray_clearable`.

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

## 3. Checks not run

- [ ] `brew install` and Docker (neither tool is on this machine).
- [ ] The Python API's rewrite check on a coarse-clock filesystem (FAT, SMB).
- [ ] Windows drive-letter and UNC paths for the report-path rule.
