# CDC golden fixture index

This directory holds the regression suite for svlens' CDC analysis. Each
fixture is one self-contained SystemVerilog design with a matching
`golden/<name>.json` recording the expected `(violations, infos,
crossings)` triple, optionally accompanied by a `<name>.sdc` file when
the test exercises SDC-driven clock declarations.

The runner is `tests/test_cdc_golden.sh` (invoked by ctest as the
`integration_cdc_golden` test). It compares the actual svlens output
against the golden values byte-equivalent and fails on any deviation.

The optional `make test-sva-sim` target (`tests/test_cdc_sva_sim.py`)
requires Verilator. It emits SVA for six fixtures (`03_two_ff_sync`,
`nff_sva`, `fifo_transfer_sva`, `reqack_data_sva`, `57_sync_clear_tail_sva`,
`59_shared_sync_reset_sva`) and simulates each with its `*_tb.sv` bench
twice: the valid RTL must pass, and the RTL built with the fixture's
`SVLENS_*_MUTATE` define must fail the named assertion. It catches
assertions that parse but never fire; it does not simulate the OpenTitan
SoC or every SVA template.

Before simulating, the same script checks assertion ids, and that part needs
no Verilator: `--labels-only` stops after it, and ctest runs that form as
`cdc_sva_labels` on every `make test`. For the six fixtures above and two
more whose assertion checks fewer stages than the chain has
(`58_sync_clear_unstated_sva`, `61_case_loop_sync_chain`), it requires an
assertion id with the expected suffix (`_3ff`, `_4ff`, ...) and that every
flop-chain id's `_<N>ff` equals the crossing's `sync_stages`.

## Paired detection and false-positive checks

Run the CDC pairs and connectivity suites from a configured build.

```bash
ctest --test-dir build -R '^(cdc_pair_|conn_((port|width|driver)_pairs|origins|partial_inputs|unread|unread_inputs|sgdc_(paths|diff))$)' --output-on-failure
```

Each [paired](paired/) test starts with an authored RTL example and the SGDC
used in the comparison. It edits one dependency or clock contract at a time
in a temporary directory and checks the affected rule, grade and receivers.
The tests use the public CLI and require no commercial tools.

| Suite | Examples | What changes |
|---|---:|---|
| [Crossings](paired/crossings.py) | 12 | Reset membership, pulse encoding, hierarchy, parallel chains and two mixed-protection buses |
| [Receivers](paired/receivers.py) | 3 | Reset fanout, independent domains and shared inputs across instances |
| [Ports](paired/ports.py) | 9 | First-stage exposure, enable, XOR, bus copying and missing lanes |

The [structural comparison](../../docs/benchmarks/spyglass-structural-2026-12-22.md)
started with 43 differences on 22 of these designs. The clock-swap cases
now require the independent reset receivers. `bus_logic` requires a
receiver-specific coherency caution. The five output aliases must resolve
to FFs in the reported paths, even when those paths include other receivers.

The other two designs, `handshake__req_comb_before` and
`gray_fifo__gray_one_ff`, require separate evidence for bit zero and the
upper lanes. Both keep the bus violation. A pure permutation in `bus_shift`
clears the branch violation while keeping the bus skew review. `bus_drop`
checks the missing, repeated and single-copy lanes separately.
Further mutations exercise disjoint masks, constant inversion, shared
qualifiers and first-stage taps. Each mixed transfer remains blocking.

The [SGDC path suite](../test_conn_sgdc.py) changes the wiring and the
required or forbidden endpoints independently. It checks shared files,
literal paths, nested outputs, aliases, contested drivers and unsupported
logic. The [diff suite](../test_conn_sgdc_diff.py) changes a destination
without touching the physical connections and checks the exit code.

The [port suite](../test_conn_port_pairs.py) repairs one of 26 findings at
a time across 28 ports and keeps eight clean bindings in scope. The
[width suite](../test_conn_width_pairs.py) checks 23 loss/control pairs,
seven padding or extension cases and an arithmetic expression. It also
checks that `all` with an 8 ns SGDC produces the same connectivity report
as `conn` under both width policies.

The [partial input suite](../test_conn_partial_inputs.py) checks actual
wire gaps, constants, replication, unknowns, register branches and the
4,096-bit tracking boundary. The [origin suite](../test_conn_origins.py)
separates local reads from bits already diagnosed at a receiver. The
[unread input suite](../test_conn_unread_inputs.py) covers aliases, array
indices, generates, assertion guards and unresolved wildcard bindings.

The [driver suite](../test_conn_drivers.py) exercises overlapping slices,
registered outputs, high impedance, parent bindings and port filters.
The [origin suite](../test_conn_origins.py) follows missing bits upstream.
The [unread suite](../test_conn_unread.py) checks optional whole-signal
warnings with readers, open bindings and assertion-only readers.

The [OpenTitan SPI test](../../bench/opentitan/cdc_audit/test_spi_paths.py)
uses a [prepared checkout](../../bench/opentitan/README.md) and skips with
code 77 if the pinned inputs are unavailable. It checks 596 absent paths
and 198 retained cautions, including 144 unresolved paths monitored for
changes. Replay an undeclared top_earlgrey JSON report with
`python3 bench/opentitan/cdc_audit/test_spi_paths.py --report PATH`.

## Data-hold

`hold/` has transfers for the [data-hold check](../../docs/schema/cdc_report.md#data-hold).
[test_cdc_payload_hold.py](../test_cdc_payload_hold.py) (ctest
`cdc_payload_hold`) reads the expected verdict from the module name:

| Name | Transfer | Expected |
|---|---|---|
| `held_*` | the source keeps the payload | INFO `mux_sync`, or `none` if no capture reads the payload, `proven` |
| `run_*` | the payload can change before a capture | `violated` with a trace |
| `open_*` | the search cannot decide | CAUTION or VIOLATION, `unproven` |
| `raw_*` | held, but under a condition: the capture reads an unsettled signal, the design starts from initial values, or a pin that is not known as a reset stays inactive | VIOLATION, `proven` |
| `sgdc_*` | depends on the SGDC file in the test | one verdict for each file |
| others | parameters, or several transfers | the test names each one |

The labels were checked in RTL simulation with random inputs, clock ratios from
1:12 to 12:1 and clocks that drift against each other. Other resets followed
`rst_n`, apart from `srst` in `run_*`, and a scan or test mode pin kept one value:

- In `held_*`, no payload changed close to its capture. `held_buffers` has two
  payloads, and only the one that the capture does not select changed. In
  `held_other_entry` and `held_own_entry` no capture reads the payload.
- In `run_*`, the payload did change close to a capture. The exceptions need
  something that such a simulation does not do by itself:
  - Two flops read different values of one signal: `run_cleared_copies`,
    `run_copies_differ`, `run_pin_twice`, `run_split_flags`, `run_split_state`,
    `run_two_samplers` and `run_two_synchronizers`.
  - A register is cleared at the edge that reads it: `run_closing_word` and
    `run_mode_clear`.
  - The capture is in the first edges after reset, which were not counted:
    `run_early_pin`.
- Every trace of `run_*` was repeated edge by edge, from several start states.

[data_hold_guard.sv](hold/data_hold_guard.sv) checks whether a decoded
grant and its mutually exclusive idle condition let a wide input affect
a launch. With `Bypass=0`, both the mux and the mask reduce to `d`.
A capture can still see an update to `d`. At 128 BDD nodes the expected
data-hold verdict is `violated`. With `Bypass=1` the wide input is live,
so the same budget leaves the check `unproven`. Both variants have a
counterexample at the default node limit.

## Golden file keys

Every `golden/<name>.json` holds:

| Key | Checked against |
|-----|-----------------|
| `expected_violations` | svlens' exit code and the report's VIOLATION count (no fixture passes `--strict`) |
| `expected_infos` | the report's INFO count |
| `expected_crossings` | the number of crossings in the report |

Optional keys, each checked only when present:

| Key | Checked against |
|-----|-----------------|
| `expected_sync_types` | every crossing's `sync_type`, in report order (`none`, `two_ff`, `three_ff`, `n_ff`, `handshake`, ...) |
| `expected_sync_stages` | `sync_stages` in report order, for the crossings that carry one (flop chains and the patterns built on them); the others are skipped |
| `expected_sva_ids` | the run adds `--emit-sva`; the `sva_assertion_id` of every crossing that has one, in report order (a crossing without an assertion has a null id and is skipped, so `[]` pins "no crossing has an assertion") |
| `expected_sva_text` | strings that must each appear in the emitted SVA file (a fixed-string match within one line); read only when `expected_sva_ids` is present |
| `expected_rules` | every crossing's `rule`, in report order (`[]` pins "no crossing") |
| `expected_recommendation_contains` / `expected_recommendation_absent` | fixed strings that must / must not appear in the report (for hints that ride in the recommendation, e.g. `Ac_cdc08`) |

Values hold no double quotes: the runner reads them with `grep`.

## Pairing principle

Every detection rule that fires on at least one fixture has both:

- **Positive (issue) fixture** — exercises the unsafe pattern. svlens
  must report a violation / caution.
- **Negative (clean) fixture** — exercises the same structural pattern
  but with the issue removed. svlens must NOT raise the same rule.

This lets us catch both **false negatives** (a real issue that goes
unflagged) and **false positives** (a clean design that gets flagged
anyway) on every rule.

## Rule coverage matrix

| Rule | Description | Positive | Dedicated negative |
|------|-------------|----------|--------------------|
| `Ac_cdc01` | missing 2-FF synchronizer | `02_missing_sync` (1 VIOL) | `27_neg_ac_cdc01_proper_sync` (1 INFO) |
| `Ac_cdc01` | missing synchronizer with a clock-to-clock `set_multicycle_path` (recorded setup/hold, never a downgrade) | `95_multicycle_missing_sync` (1 VIOL, setup 2 / hold 1 recorded) | `96_neg_multicycle_pin_selector` (pin-targeted declaration skipped with warning, no record; still 1 VIOL) |
| `Ac_cdc01` | async-FIFO storage data path recognized as a structure (`fifo_structure` annotation; storage VIOLATION becomes INFO `async_fifo`) | `98_neg_async_fifo_binary_ptr` (binary pointers: no recognition, 3 VIOL); `99_neg_async_fifo_fake_gray_function` (identity function: no FIFO annotation, 3 VIOL and 2 CAUT) | `97_async_fifo_storage_downstream` (dec2gray function proven by evaluation: storage 2 INFO async_fifo, pointers 2 INFO, unrelated level 1 VIOL); `100_async_fifo_depth1` (depth-1 storage[0] plus 1-bit toggle pointers both ways: storage 2 INFO async_fifo, pointers 2 INFO, unrelated level 1 VIOL) |
| `Ac_cdc01` | req/ack downstream control tracing (held-data/control traces into a recognized `prim_sync_reqack` destination FSM/ack flop become INFO `handshake`; the req/ack pair is the reported crossing) | `105_neg_reqack_no_sync` (same-named module without synchronizers inside: 4 VIOL); `106_neg_reqack_third_domain` (third-domain control into the ack: 2 VIOL, request-domain traces INFO) | `104_reqack_downstream_control` (spi_host-style held command + ack gated by the synchronized request: 0 VIOL, 2 CAUT named boundary, 12 INFO handshake) |
| `Ac_cdc01` | single-stage destination FF (insufficient) | `14_single_ff_only` (1 VIOL) | `04_three_ff_sync` (1 INFO) |
| `Ac_cdc01` | missing synchronizer behind logic at a module boundary | `64_xor_boundary_logic` (8 VIOL), `63_xor_uart_capture` (3 VIOL) | `64_xor_boundary_logic` `u_rx_same` (same clock, no crossing) |
| `Ac_cdc01` | missing synchronizer behind logic (stays a VIOLATION; the recommendation adds Ac_cdc02) | `65_xor_comb_unsynced` (4 VIOL) | `66_xor_port_expr_sync` (synchronized: 2 CAUT Ac_cdc02) |
| `Ac_cdc01` | missing synchronizer, the source read in a module function's body (directly, through a nested call or an always_comb, or called in a generate block that declares a signal of the same name) | `func_body_read` (6 VIOL; `test_cdc_cli_usage.sh` checks each source and its line) | `neg_func_body_read` (formals, locals, a package variable, a same-domain bit and a calling generate block's same-named signal are no source; 2 INFO two_ff, one with a function as the second stage's input) |
| `Ac_cdc01` | missing synchronizer, the flop written through a task's output argument (body read, input argument, always_comb, one bit of a net, an inout argument's incoming value) | `task_output_read` (4 VIOL; `test_cdc_cli_usage.sh` checks each source and its line); `task_inout_read` (a block temporary passed through an inout, an inout copied to an output: 2 VIOL; an inout the task overwrites with a constant: no crossing) | `task_output_read` `s1` (a task writing a 2-FF synchronizer's first stage: 1 INFO two_ff); `task_split_outputs` (each output takes only the input copied to it: 1 INFO two_ff, no crossing into the other output); `task_branch_outputs` (if, case, a module signal, a local, a shadowing generate block, expressions of one argument: 8 INFO two_ff and 1 CAUT Ac_cdc02, no crossing into an output the source does not reach; a module-signal guard, a loop-written output, an argument written in one branch, [both the module write and its copy-out](../../bench/cdc_structural/tasks/bindings/branch_effects/words/mixed/README.md#original-receiver-check), a wider output and a second condition in an always_comb give 7 VIOL) |
| `Ac_cdc01` | missing synchronizer, a function body's `q[k]` read with constant arguments (genvar, literal, through a nested call, part-select) | `func_index_arg` (47 VIOL: one bit per call; a run-time argument, an index the body changes, recursion read all of q, and the bits that never arrive are INFO) | `func_index_arg` (no call reads the bits it does not select; a flop named like the index argument is not read) |
| `Ac_cdc02` | combinational logic before sync FF | `05_comb_before_sync` (1 CAUT), `66_xor_port_expr_sync` (2 CAUT, logic in a port connection), `94_comb_before_sync_rule` (1 CAUT, rule pinned) | `28_neg_ac_cdc02_clean_path` (1 INFO); logic on a related-clock CAUTION with no synchronizer keeps `Ac_cdc01`: `93_related_clock_comb_logic` (1 CAUT, Ac_cdc08 hint kept) |
| `Ac_cdc02` | a function that computes (`!a` in its body, `!x` of its argument) at a synchronizer input | `func_logic_sync` (2 CAUT) | `func_logic_sync` `s2_copy` (a function returning its argument between the stages) and `s1_local` (returning a local set to its argument): 2 INFO two_ff; `s2_mid` (logic between the stages: 1 VIOL) |
| `Ac_cdc03` | reconvergence (separately synchronized signals from a common launch domain join downstream) | `102_ac_cdc03_same_launch_domain` (2 CAUT) | `101_neg_ac_cdc03_async_launch_domains` (asynchronous launch domains join in the receiving domain: 2 INFO, no coherence to lose); `29_neg_ac_cdc03_distinct_pairs` (Ac_cdc03 silent; fan-out CAUT fires instead) |
| `Ac_cdc06` | FF-generated async reset crossing without a destination reset synchronizer (VIOLATION; gates without `--strict`) | `19_missing_reset_sync` (1 VIOL), `inverted_reset_alias` (runner VIOL) | `30_neg_ac_cdc06_synced_reset` (1 INFO), `80_neg_async_assert_reset_sync` (async-assert/sync-deassert chain stages exempt, 0 crossings); conditional/overwritten inversion unit tests stay unresolved |
| `Ac_cdc11` | source signal crosses to multiple async domains | `20_fanout_mixed_sync` (1 VIOL + 1 CAUT) | `03_two_ff_sync` (1 INFO, single dest) |
| `Ac_cdc07` | non-power-of-2 FIFO storage depth or suspected wrap from a depth-related signal | `81_ac_cdc07_nonpow2_fifo` (1 CAUT) | `82_neg_ac_cdc07_pow2_fifo` (natural overflow, 1 INFO) |
| `Ac_cdc08` | fast-to-slow related-clock transfer stability hint (rides in the recommendation; SDC periods + generated clock) | `83_ac_cdc08_fast_to_slow` (1 CAUT with hint) | `84_neg_ac_cdc08_slow_to_fast` (1 CAUT, no hint) |
| `Ac_cdc09` | clock signal used as data input | `85_ac_cdc09_clock_as_data` (1 CAUT) | `86_neg_ac_cdc09_data_sampled` (registered data via 2-FF, 1 INFO) |
| `Ac_cdc10` | registered data used as an undeclared clock | `87_ac_cdc10_data_as_clock` (1 CAUT) | `88_neg_ac_cdc10_declared_generated` (SDC `create_generated_clock`, 0 crossings) |
| `Ac_cdc12` | potentially quasi-static source (name heuristic) repeats the crossing as an INFO hint | `89_ac_cdc12_quasi_static_cfg` (2 INFO) | `90_neg_ac_cdc12_dynamic_data` (1 INFO) |
| `Ac_cdc04` | wide-bus crossing without gray code or handshake | `15_bus_cdc_no_gray` (1 CAUT) | `32_neg_ac_cdc04_single_bit` (1 INFO) |
| `Ac_cdc04` | life-cycle multirail transfer (`prim_lc_sender` prim_flop into `prim_lc_sync` prim_flop_2sync at equal width becomes INFO `multirail`; encoding/quasi-static/fail-safe decode assumed) | `108_neg_lc_direct_capture` (combinational decode, direct bus capture, and `AsyncOn=0` pass-through without a synchronizer: 3 VIOL); `109_neg_lc_fake_sender` / `110_neg_lc_fake_sync` (same-named module without the internal prim_flop / prim_flop_2sync structure: 1 CAUT each) | `107_lc_multirail_sync` (sender into synchronizer plus equality decode: 0 VIOL, 0 CAUT, 1 INFO multirail); `121_declared_lc_quasi_static` (108 design + `--declare` quasi-static: 3 INFO on the declaration) |
| `Ac_cdc04` | alert differential pair (`prim_alert_sender`/`prim_alert_receiver` 2-bit `prim_generic_flop` legs into `prim_diff_decode` `prim_flop_2sync` in the opposite primitive, both legs in the same decoder, becomes INFO `diff_pair`; encoding/leg-skew bound/handshake assumed) | `118_neg_alert_fake_sender` (name-only sender, plain register: 2 CAUT); `119_neg_alert_plain_split_capture` (plain per-leg 2sync, no skew FSM: 2 CAUT); `120_neg_alert_one_leg_decode` (only one leg reaches the decoder: 2 CAUT) | `117_alert_diff_pair_sync` (alert pair forward + ack pair back: 0 VIOL, 0 CAUT, 4 INFO diff_pair) |
| `Ac_cdc01` | OTP buffered-partition output (`otp_ctrl_part_buf` dout_gate_q/data_q, quasi-static by design) captured without a receiver synchronizer | `111_neg_otp_hwcfg_direct_capture` (enable_e equality decode and raw gated-bus capture: 4 VIOL = 2 sources x 2 dests) | none recognized: quasi-static intent without a synchronizer/handshake/FIFO stays VIOLATION (top_earlgrey HW_CFG 582 held); `122_declared_otp_hwcfg_quasi_static` (same design + `--declare` quasi-static: 4 INFO on the declaration) |
| `Ac_cdc01` | level interrupt (`prim_intr_hw` intr_o, held until serviced) captured without a synchronizer | `112_neg_intr_plic_gateway_capture` (PLIC gateway src_q/ip_o/ia parallel capture, no 2-FF: 3 VIOL); `113_neg_intr_direct_core_capture` (timer irq direct into core, combinational mip/pending fanout: 3 VIOL) | none recognized: held-level protocol without a synchronizer/handshake/FIFO stays VIOLATION (top_earlgrey intr_o 748 held); `123_declared_intr_plic_async_input` / `124_declared_intr_direct_async_input` (same designs + `--declare` async-input: 3 INFO each on the declaration) |
| `Ac_cdc01` | SW register bank captured in a sibling divided/gated branch of the same structural clock root (clkmgr div4_peri -> io_peri/div2_peri) | `115_neg_async_sw_reg_direct_capture` (asynchronous usb/spi capture, no synchronizer: 2 VIOL); `116_neg_fake_clock_div` (name-only `prim_clock_div` toggling on another clock, ambiguous root: 1 VIOL) | `114_divided_clock_structural` (unique shared root through counter dividers + gated peri branches: 2 CAUT divided, phase/setup-hold review, not INFO, no `--declare` guidance); `125_declared_async_sw_reg_quasi_static` (115 design + `--declare` quasi-static: 2 INFO on the declaration) |
| `Ac_cdc05` | flop clock driven by combinational expression (raw mux without glitch-free primitive or SDC declaration), or by a `sel ? a : b` mux inside a child instance | `21_clock_mux` (1 VIOL), `usage/submodule_clock_mux` (CLI test, 1 VIOL) | `34_neg_ac_cdc05_safe_mux_cell` (registered safe cell via `--glitch-free-mux-cell`, 0/0/0; 1 VIOL without the flag, checked by `test_cdc_cli_usage.sh`), `35_neg_ac_cdc05_sdc_clock_mux` (SDC `create_generated_clock`, 0/0/0) |

The `27`-`30` fixtures are minimal mirrors of their positive
counterparts -- same structural shape, just with the issue removed --
so a regression that re-introduces a false positive on those patterns
will fail the golden immediately.

## CLI usage fixtures (`usage/`)

`tests/cdc/usage/` holds small designs used only by `tests/test_cdc_cli_usage.sh`
(ctest `cdc_cli_usage`), which checks the command-line contract rather than
golden counts: exit 255 for usage/input/write errors, strict `--sdc`,
`--clock-yaml`, `--waiver` and `--cdc-config` loading, `-q` output, waiver
provenance, `--sync-cell` (`sync_cell.sv`), `--glitch-free-mux-cell`
(`submodule_clock_mux.sv`), and `-v <libfile>` forwarding (`lib_user.sv` +
`lib_cell.sv`). It also covers `--sync-stages` counting the real chain length
(`sync_stage_count.sv`: a 4-FF chain and 3/4-stage shift-register syncs),
parameter-selected clocks that are not Ac_cdc05 muxes
(`param_clock_select.sv`), a top named like a built-in sync cell that keeps
its VIOLATION (`top_named_sync.sv`), SDC pins inside generate-for entries
(`generate_pins.sv`), the 254 cap on the findings exit code
(`many_violations.sv`), and `--extended-checks` on a gated clock whose
enable is a system function's value (`time_gated_clock.sv`).

## "No false positive" guards

Some fixtures exist purely to ensure svlens does NOT invent issues that
aren't there:

| Fixture | Guards against |
|---------|----------------|
| `01_no_crossing` | reporting any crossing on a single-clock design |
| `10_naming_no_false_clock` | promoting a `*_div2`-named data register to a phantom generated clock |
| `17_reset_synchronizer` | reporting a crossing for a reset-sync chain with an external async port |

## Synchronizer-pattern fixtures

Designs that exercise specific real-world synchronizer idioms. Each
should land as INFO (recognised) when the pattern is legitimate.

| Fixture | Pattern |
|---------|---------|
| `06_submodule_sync` | 2-FF sync inside a sub-module instance |
| `07_handshake_req_ack` | bidirectional 4-phase req/ack |
| `08_gray_fifo_ptr` | gray-coded async FIFO pointer (Cummings 2002) |
| `09_pulse_sync` | toggle + 2-FF + XOR pulse synchronizer |
| `11_sdc_async_groups` | SDC `set_clock_groups -asynchronous` + 2-FF sync |
| `13_three_domain_chain` | A -> B -> C, two hops with 2-FF sync each |
| `18_internal_reset_cdc` | async assert + 2-FF deassert chain |
| `22_two_level_submodule_sync` | 2-level submodule depth + continuous-assign rename |
| `25_nested_sync_clock_inherit` | 3-level clock-domain inheritance through wrappers |

## Wide-bus crossings (Ac_cdc04)

These fixtures use multi-bit registers crossing through plain
TwoFF/ThreeFF chains. Even though each bit individually has a proper
synchronizer, bits resolve metastability at different cycles, so the
receiver can momentarily see intermediate values. svlens flags this
as Ac_cdc04 ("wide-bus crossing without gray code or handshake").
The legitimate fix is gray coding the bus or gating with a single-bit
handshake -- see fixture 08 (gray_fifo_ptr) and 07 (handshake_req_ack).

| Fixture | Pattern |
|---------|---------|
| `15_bus_cdc_no_gray` | 4-bit bus through per-bit 2-FF chain (1 CAUT Ac_cdc04) |
| `23_packed_array_indexed` | per-bit 2-FF inside generate-for, no gray code (4 CAUT Ac_cdc04) |
| `24_genfor_module_sync` | per-bit sync MODULE INSTANCE inside generate-for (4 CAUT Ac_cdc04) |
| `26_genfor_in_wrapper_clock_inherit` | clock-inheritance + per-bit gen_sync (4 CAUT Ac_cdc04) |

## Cross-instance synchronizer recognition (resolved)

| Fixture | Pattern |
|---------|---------|
| `33_always_comb_sync_chain` | OpenTitan prim_flop_2sync style: two separate `flop_w` submodule instances chained via parent-scope wire. `findNextFF` walks adjacent submodule instances at the dst-domain side and recognises sync_type=two_ff. |
| `38_neg_cross_inst_missing_2nd_stage` (paired neg) | Same wrapper but with only ONE sub-flop instance: VIOLATION as expected (no over-classification). |

## Verilog-2005 reg-driven port chain (resolved)

| Fixture | Pattern |
|---------|---------|
| `36_v2005_reg_port_chain` | ZipCPU afifo idiom: output ports declared as `reg` and driven directly by `always @(posedge clk)` blocks per clock domain. |

## Concat-LHS sync chain (resolved)

| Fixture | Pattern |
|---------|---------|
| `37_concat_lhs_sync_chain` | ZipCPU afifo `{wq2, wq1} <= {wq1, rgray};` idiom that compresses a 2-FF sync into a single concat assignment. Bit-aware positional matching in `ast_utils.cpp` and `ff_classifier.cpp` resolves each LHS slice to its matching RHS slice; the spurious `rgray → wq2` direct edge is eliminated, and the chain is recognised as sync_type=two_ff. Validated against the ZipCPU `wb2axip/rtl/afifo.v` upstream — 0 VIOLATION / 0 CAUTION / 2 INFO crossings (rgray and wgray). |

## Macro / include path workflow (resolved)

Some downstream RTL projects (VeeR-EH1, BlackParrot, OpenTitan,
nv_small) rely heavily on `\`include` headers and `-D` preprocessor
defines to gate which synchronizer backend is compiled. svlens
forwards `-I`, `-D`, `-f`, `-F`, `-y`, and `+libext+` to the slang
preprocessor (see `src/CompilationSession.cpp::expandFilelists`),
matching the de-facto Verilog/SystemVerilog command-line conventions.

The golden runner reads optional `<fixture>.flags` sidecars (one
whitespace-separated token per line; `#` comments allowed) so a
fixture can opt into rule-specific runner flags (`--sync-cell`,
`--glitch-free-mux-cell`) or compilation flags (`-I`, `-D`) without
bloating every fixture invocation.

| Fixture | Pattern |
|---------|---------|
| `39_macro_gated_sync` | `\`SYNC_2FF` macro defined in `inc/macro_sync_chain.svh`; runner passes `-I tests/cdc/basic/inc -D SYNC_BACKEND_2FF` via the `.flags` sidecar. |
| `40_neg_macro_gated_no_sync` (paired neg) | Same macro / include workflow but with a `\`SYNC_DIRECT` backend that omits the metastable stage; VIOLATION as expected. |

### Shift-register-style synchronizer recognition (resolved)

`pulp-platform/common_cells/src/sync.sv` implements the 2-FF (or N-FF)
synchronizer as a single multi-bit register with an internal shift:

```systemverilog
logic [STAGES-1:0] reg_q;
always_ff @(posedge clk_i, negedge rst_ni)
    if (!rst_ni) reg_q <= '0;
    else         reg_q <= {reg_q[STAGES-2:0], serial_i};
```

svlens models `reg_q` as a single multi-bit FF node. Commit `8d2ec38`
added a fallback in `sync_verifier::detectSyncPattern` that recognises
the self-shift fanin signature as a TwoFF synchronizer, so crossings
through this chain are no longer reported as VIOLATIONs.

`cdc_fifo_gray` (focused filelist) post-fix: 0 VIOLATIONS / 8 CAUTIONS,
where the cautions are Ac_cdc03 reconvergence (multiple bits across
the same domain pair, identical handling to fixture 23). The
underlying data-path tracing remains end-to-end correct.

## Stage counting and stage-transfer assertions (53-62, 67)

A flop is a synchronizer stage only if, on every pass through its always
block outside its recognized asynchronous reset branch, every bit is
written, the last write to each bit copies the same bits of the previous
stage unchanged or sets a constant, and every bit is copied on some pass.
A write to a packed struct member writes the member's bits: a constant ties
them off, any other value is not the stage's copy. Case items (with their
default) and loops with constant bounds are walked; anything else that may
write the flop (a dynamic loop, a break, a user task) makes it no stage. The
stage-transfer assertion (`--emit-sva`) checks the counted chain on the
clock edges where a 1-bit synchronous reset or clear is inactive (the
antecedent before `|=>`); a condition it cannot state (a case item, a
multi-bit test, a signal the block writes with a blocking assignment,
another event of the sensitivity list such as `por_n`) shortens the
assertion, and its id keeps the chain's `_<N>ff`.

| Fixture | Pattern |
|---------|---------|
| `53_neg_unused_module_flops` | Only the `--top` hierarchy is analyzed: an uninstantiated module's crossing neither appears nor turns the real 2-FF sync into an Ac_cdc03 CAUTION (1 INFO two_ff). |
| `54_shift_sync_tail_flop` | pulp `sync.sv` shift register (3 stages) followed by a 1-bit flop: n_ff, sync_stages 4. |
| `55_neg_deserializer_stage_count` | An 8-bit deserializer read in parallel exposes its first stage (Ac_cdc05 VIOLATION, two_ff, sync_stages 2). |
| `56_neg_enabled_reg_after_sync` | An enabled register after a 2-FF sync is no third stage: two_ff, sync_stages 2. |
| `57_sync_clear_tail_sva` | Third stage with a 1-bit synchronous clear: three_ff/3, every stage asserted under `!clr \|=>` (simulated by `make test-sva-sim`). |
| `58_sync_clear_unstated_sva` | Third stage cleared on a 2-bit mode: three_ff/3, stages 1-2 asserted, id `cdc_INFO_1_3ff` (labels check). |
| `59_shared_sync_reset_sva` | 3-FF chain in one block with a shared synchronous reset: three_ff/3, every stage asserted under `!srst \|=>` (simulated). |
| `60_neg_last_write_override` | `s3 <= s2; s3[0] <= 1'b0;`: the last write wins, s3 is no stage (two_ff/2, no `s3 == $past(s2)`). |
| `61_case_loop_sync_chain` | Stages written in a case statement and a constant-bound for loop: n_ff/4, stages 1-2 asserted (labels check). |
| `62_case_loop_missing_sync` | Flops written only in a case item or a loop are found: 2 VIOL (used to be 0 crossings). |
| `67_neg_struct_member_override` | `s3 <= s2; s3.a <= 1'b0;` on a packed struct: the member write overrides its bits as a bit select does, s3 is no stage (two_ff/2, no `s3 == $past(s2)`; used to be three_ff/3). |

`18_internal_reset_cdc` and `30_neg_ac_cdc06_synced_reset` pin the
`por_n` case: their 2-FF chain under an asynchronous control svlens does
not recognize as a reset by name gets no stage-transfer assertion
(`expected_sva_ids: []`), never a `por_n |=>` antecedent.

## Crossings through logic at module boundaries (63-66, 68-71)

A clk_b register (a UART receive register) capturing the XOR of clk_a
flops. Connectivity resolves names through plain port connections, flop
outputs, and the assigns, net declaration assignments (`wire w = a ^ b;`)
and always_comb / always_latch writes of the capturing instance, where every
write to a net counts (a default assignment first hides nothing). When they
find no source flop, it walks the elaborated instances: input port
connections that are expressions, assigns, net declaration assignments and
combinational always blocks (`always @*` included) in any instance, and
logic behind a child's output port. The walk follows declarations (a net of
one generate block is not a same-named net of another). Both follow bits: a
reader of `bus[1]` or of a packed struct member is fed by the drivers of
those bits only, and a reader of `w[0]` of `assign w = {a, b};` by `b`
only. A function call reads its arguments. Logic in front of a
crossing with no synchronizer keeps it an Ac_cdc01 VIOLATION (the
recommendation adds Ac_cdc02); logic in front of a synchronizer is an
Ac_cdc02 CAUTION.

| Fixture | Pattern |
|---------|---------|
| `63_xor_uart_capture` | Regression guard: the XOR inside the UART's always_ff (operands on two ports) and a one-module `a_q ^ b_q` (clk_a ^ clk_b) capture: 3 VIOL. Already reported before the hierarchy walk. |
| `64_xor_boundary_logic` | XOR in a port connection, in a two-source parent assign, behind the source module's output port, and two levels up through a wrapper: 8 VIOL (used to be 0 crossings); `u_rx_same` (clk_a capture) is no crossing. |
| `65_xor_comb_unsynced` | XOR in an assign and an always_comb inside the UART, no synchronizer: 4 VIOL (used to be 4 Ac_cdc02 CAUTIONs, exit 0). |
| `66_xor_port_expr_sync` | 2-FF synchronizer fed `.i_bit(a_q ^ b_q)`: 2 CAUT Ac_cdc02 two_ff/2 (used to be 0 crossings). |
| `68_neg_bus_slice_domains` | Bits of a net (child outputs, assigns to bits, an LHS concatenation, and an assign, always_comb write or net declaration assignment of a whole net `{b_q, a_q}` in the reading module) and members of a packed struct from clk_a and clk_b; every clk_b reader reads clk_b bits only: no crossing (used to be 7 false VIOL; 2 false CAUT before the hierarchy walk). |
| `69_bus_slice_sync` | Each bit of a clk_a bus synchronized on its own: 2 CAUT Ac_cdc03 two_ff/2, each synchronizer from its own bit (used to be 4 crossings). |
| `70_xor_comb_netdecl_func` | XOR in an always_comb that sets a default first (in the UART and in the parent), in a net declaration assignment, and in a function call on a port: 8 VIOL (used to be 2). |
| `71_neg_generate_scope_nets` | Two generate blocks each declare a net `t`, one from clk_a, one from clk_b; g1's clk_b flop reads g1.t: no crossing (used to be 1 false VIOL). |
| `72_neg_generate_loop_same_names` | Two generate loops each declare a flop `r`, g_a's on clk_a and g_b's on clk_b, each read in its own domain: no crossing (used to be 1 false VIOL: both entries were `genblk0.r`, one flop). |
| `73_generate_loop_same_names_xdom` | Loop g_src's clk_a flop `r` feeds loop g_dst's clk_b flop `r`: 1 VIOL `g_src[0].r -> g_dst[0].r` (used to be 0 crossings: both were `genblk0.r`). |
| `74_generate_written_var_xdom` | Module-scope `q[i]` written in loop g_ch and `p` written in if-generate g_if on clk_a, read in the module on clk_b: 3 VIOL, one per written flop (used to be 0 crossings). |
| `75_generate_self_written_var_xdom` | If-generate g_rw writes `q[2]` on clk_b and reads `q[0]` (written in loop g_w on clk_a) and its own `q[2]`: 1 VIOL `g_w[0].q -> g_rw.z` (used to be 0 crossings: the read found g_rw's own flop). |
| `77_deep_hierarchy_missing_sync` | Unsynchronized crossing 41 hierarchy levels below the top: 1 VIOL (used to be 0 crossings, exit 0: the connectivity walk stopped descending at ancestor-chain depth 32). |
| `78_deep_hierarchy_two_ff_sync` | Proper 2-FF synchronizer at the same depth: 1 INFO `two_ff` (used to vanish the same way). |
| `79_comb_output_fanout` | Raw clk_a source combined with its synchronized copy at the output (`q = s2 & qa`): 1 INFO `two_ff` + 1 CAUTION `Port_output` in default mode (used to need `--extended-checks`). |
| `80_neg_async_assert_reset_sync` | Async-assert / sync-deassert reset chain (constant-load stage 1, plain-copy stage 2, both async-reset by the clk_a flop): no finding (used to be 2 Ac_cdc06 CAUTIONs on the chain stages). |

## Adding a new fixture

1. Pick the next free number `NN` (currently 81 onwards).
2. Create `tests/cdc/basic/NN_<name>.sv` with the design under test.
3. (Optional) Create `tests/cdc/basic/NN_<name>.sdc` if the test
   needs SDC clock declarations. The runner picks it up automatically.
4. Run svlens against the fixture and confirm the `(violations, infos,
   crossings)` it actually produces.
5. Create `tests/cdc/golden/NN_<name>.json` with the matching
   expectations: at least `{"expected_violations": N, "expected_infos":
   N, "expected_crossings": N}`, plus any optional key from
   [Golden file keys](#golden-file-keys) the fixture is about (sync type,
   stage count, SVA id or text).
6. Register the fixture in `tests/test_cdc_golden.sh`:
   `check_fixture "NN_<name>" "<top_module_name>"`.
7. Update this README's appropriate matrix and run
   `bash tests/test_cdc_golden.sh ./build/svlens` to confirm pass.

## Running locally

```bash
make test                                              # full ctest
bash tests/test_cdc_golden.sh ./build/svlens           # CDC suite only
./build/svlens cdc tests/cdc/basic/01_no_crossing.sv \
    --top single_domain --format md                    # one fixture only
```

## External RTL coverage (Round 11 sweep)

The cumulative Round 7-11 fixes have been validated against the
following OSS RTL modules. All produce clean classification (no
false positives) and recognised synchronizers where applicable:

| Module | FFs | V | C | INFO | Notes |
|--------|-----|---|---|------|-------|
| ZipCPU `afifo.v` | 11 | 0 | 0 | 2 | Concat-LHS 2-FF idiom (rgray, wgray) recognised as `two_ff` |
| OpenTitan `prim_fifo_async.sv` | 13 | 0 | 0 | 2 | Gray-pointer crossings recognised as `two_ff` after parameter-fanin fix |
| OpenTitan `prim_pulse_sync.sv` | 5 | 0 | 0 | 1 | Toggle-based pulse sync |
| OpenTitan `prim_sync_reqack.sv` | 9 | 0 | 0 | 2 | Req/ack handshake pair both classified as `handshake` |
| CVA6/pulp `cdc_fifo_gray.sv` | 18 | 0 | 0 | 8 | Multi-level genvar + sync.sv shift-register, recognised as `johnson_counter` |
| CVA6/pulp `cdc_2phase.sv` | 9 | 0 | 0 | 0 | Top-level standalone (cross-port crossings not visible without instantiating into a 2-clock parent) |
| BlackParrot `bsg_async_noc_link.sv` | 0 | 0 | 0 | 0 | Wrapper that delegates to `bsg_async_fifo` (BSG library not vendored in this compile). svlens correctly detects 0 FFs at the wrapper level without false positives. |
| OpenTitan `prim_lc_sync.sv` | 0 | 0 | 0 | 0 | Life-cycle multi-bit sync wrapper; receiver-only standalone compile. |
| OpenTitan `prim_mubi8_sync.sv` | 0 | 0 | 0 | 0 | 8-bit multi-bit-encoded synchronizer wrapper; receiver-only standalone compile. |
| OpenTitan `prim_count.sv` | 3 | 0 | 0 | 0 | Hardened counter (single-clock); no false positives. |
| OpenTitan `prim_edge_detector.sv` | 1 | 0 | 0 | 0 | Single-clock edge detector; no false positives. |
| OpenTitan `prim_alert_receiver.sv` | 3 | 0 | 0 | 0 | Alert receiver (single-clock standalone); no false positives. |
| OpenTitan `prim_fifo_async_simple.sv` | 15 | 0 | 0 | 2 | Multi-level integration: req/ack handshake pair recognized as `two_ff` across the wrapper hierarchy. |

## Performance baseline (Round 18)

Measured on the cumulative state after Rounds 7-17 with all optimizations applied:

| Module | FFs | Crossings | `time svlens cdc` |
|--------|-----|-----------|-------------------|
| ZipCPU `afifo` | 11 | 2 | <50 ms |
| OpenTitan `prim_fifo_async` | 13 | 2 | ~11 ms |
| CVA6 `cdc_fifo_gray` | 18 | 8 | ~22 ms |

The Round 12 hash-based optimizations (`clock_db.net_by_path` lookup
replacing the linear scan, `findFFByName` suffix-scan length pre-check)
keep CDC analysis comfortably under the design-load wall-clock budget
of practical RTL CI gates.

Compilation requires `-I <common_cells>/include -I <common_cells>/include/common_cells`
for projects that use the `\`FFLARN` / `\`FF` register macros.
