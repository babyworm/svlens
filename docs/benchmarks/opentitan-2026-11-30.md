# Net declaration assignments

Sources remain pinned to OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
The local candidate binary is svlens 0.3.7 built from the working tree on
`1fc9b1c` (SHA-256 `ffd332c0aec2b4fa1433a03044a78cc286083bbc7b12fc255a10ebe71263765e`).
These are bounded structural probes.

## Defect

`wire w = expr;` is a continuous assignment. Slang stores it as the net's
initializer, not as an `assign` item, and every svlens traversal that looked
only for `assign` ignored it. Conn dropped the whole path through the net;
CDC lost comb-before-sync (`Ac_cdc02`), raw clock mux (`Ac_cdc05`), and
reset-alias (`Ac_cdc06`) findings; metrics lost the transforms in the cone.
A seeded comparison found the gap: a Gray code computed with
`wire [3:0] g = b ^ (b >> 1);` before a 2FF produced no crossing at all,
while the same logic written with `assign` produced the expected `Ac_cdc02`.

All seven traversal sites now share one helper that returns either an
`assign` item or an equivalent assignment for a net declaration assignment.
Scans that revisit a scope once per port memoize it: with a 4,000-net child,
CDC peak RSS is 25 MB at 200 output ports and 26 MB at 400, against 24 MB for
the 200-port `assign` form.
The syntax-level convention scanner also treats the initializer as RTL.
Variable initializers (`logic v = expr;`) run once and remain non-drivers.

## Observed reports

| Target | Connections | Direct | Approximate | Bit-flow gaps |
|--------|------------:|-------:|------------:|--------------:|
| AES | 2,303 | 1,593 | 710 | 696 |
| HMAC | 174 | 107 | 67 | 192 |
| UART | 341 | 276 | 65 | 167 |
| SoC | 97,726 | 65,055 | 32,671 | 25,545 |

AES, HMAC, and UART reports are identical to the previous snapshot. The SoC
gains 176 `direct` ranged rows and removes none. All of them come from the
two net declaration assignments in the pinned sources, `pwm_cdc.sv:18` and
`pwm_cdc.sv:58` (the latter inside the six-channel generate loop): register
fields reach the `prim_flop_2sync` data inputs and their inner `u_sync_1`
flops. Every added range was checked against the `reg2hw` packed-struct
layout in `pwm_reg_pkg.sv:78-85`; for example, channel 1 maps
`blink_param[1]` (`reg2hw[63:32]`) to `d_i[31:0]` and `pwm_en[1]`
(`reg2hw[499]`) to `d_i[83]`. Two new exact-range references pin the
module-scope and generate-loop forms.

Selected positive gates pass 41/41 and absent-path gates 7/7. The 20 sampled
IDs are unchanged and confirmed; the population SHA-256 is
`1def4ebafd618ebc2790b82a47ea6d70c29a115708754942c04b4cbd7316a8de`.
Source-derived direct, pass-through, and ternary-control frames remain
358/358, 16/16, and 6/6. These counts do not establish whole-design precision
or recall.

After the CDC rule family, the SoC CDC report has 247 crossings (3
violations, 223 cautions, 21 infos), up from 244 (220 cautions). The three new
cautions are:

- two `Ac_cdc02` paths from `sram_ctrl_main.nonce_q` and
  `sram_ctrl_ret_aon.nonce_q` into the RAM scrambler LFSR. Source and
  destination are gated branches of one root clock; svlens treats such pairs
  as asynchronous, as it already does for 29 other same-root pairs.
- one `Ac_cdc03` from `lc_ctrl.lc_done_q` into the `pwrmgr` slow-domain 2FF
  synchronizer, which is a real asynchronous crossing.

Follow-up (same day). The PWM register-to-synchronizer path was missing
because CDC source resolution stopped at packed-struct members of a port:
`reg2hw.cfg.clk_div.q` mapped through the port to the parent's `reg2hw.cfg.clk_div.q`,
but the parent's wire map only knew the whole `reg2hw`, and the members of
`reg2hw` inside `pwm_reg_top` are driven by `prim_subreg` output ports, not by
`assign`. Wire lookups now strip trailing member names the way flop lookups
already did, and output-port chasing follows grandchild output connections
(`.q(reg2hw.x.q)`). The earlier note that a pure concatenation before the
synchronizer is classified `Ac_cdc02` is stale: the plain-vector control now
reports `Ac_cdc04` (multi-bit bus through a 2FF).

The SoC CDC report grows from 247 to 371 crossings (17 violations, 329
cautions, 25 infos); no earlier crossing is removed or reclassified, and CDC
time is unchanged (1.2 s). The additions are 89 `Ac_cdc03` cautions
(register fields into 2FF synchronizers, e.g. `adc_ctrl`, `pwm`, `usbdev`),
10 `Ac_glitch02` cautions on `clkmgr` status synchronizers, 3 `Ac_cdc04`,
2 `Ac_cdc02`, 6 Ac_cdc01 infos/cautions, and 14 `Ac_cdc01` violations.
Each violation was then checked against the RTL:

| Rows | Path | Verdict |
|-----:|------|---------|
| 5 | `pwrmgr` `u_reg.u_control_*.q` -> `i_cdc.slow_*_o` | False positive, fixed. The slow flops load only under `slow_cdc_sync`, the `dst_pulse_o` of `prim_pulse_sync i_slow_cdc_sync` (`pwrmgr_cdc.sv:96-103,161`), an XOR of two flops after the 2FF level synchronizer. |
| 4 | `otp_ctrl_kdi.{key,nonce}_out_q` -> `flash_hw_if.{addr,data}_key_o`, `rand_*_key_o` | False positive, fixed. Capture is `addr_key_req_d && addr_key_ack_q` (`flash_ctrl_lcmgr.sv:251-258`); the ack is `prim_sync_reqack.src_ack_o`, an `always_comb` case on the requester-side phase flop over the 2FF-synchronized OTP ack. |
| 2 | `spi_host{0,1}` `u_packer.data_q` -> `u_rx_async_fifo.g_storage_mux.storage` | False positive, fixed. Both run on `clk_core_i` (`spi_host.sv:438`, `spi_host_data_cdc.sv:171`). Each subtree that clocked flops from that port minted its own auto-detected source, because `spi_host` and `spi_host_data_cdc` themselves clock nothing on it. |
| 1 | `spi_device` `u_reg.u_txf_ptr_wptr.q` -> `u_fwmode.u_txf_ctrl.wptr_q` | Real, kept. `sram_clk` is `prim_clock_mux2` of the SPI clock and `clk_i`, then gated (`spi_device.sv:492-515`). Firmware uses the TX FIFO only in FwMode, where it selects `clk_i`, but without mode constraints the capture clock can be the SPI clock. A `set_case_analysis` on the mode select would waive it. |
| 2 | `aon_timer` `u_sync_{wdog,wkup}_intr.u_sync_2.q_o` -> `rv_plic.u_gateway.src_q` | Real, kept. The PLIC samples `intr_src_i` without a synchronizer; OpenTitan treats interrupts as quasi-static levels. |

The same qualified-capture fix also reclassifies the pre-existing violation
`pwrmgr i_slow_fsm.cause_q -> i_cdc.pwrup_cause_o` to `INFO`: `pwrup_cause_o`
loads only on `pwrup_cause_chg = pwrup_cause_toggle_q2 ^ pwrup_cause_toggle_q`
(`pwrmgr_cdc.sv:223-229`). Its reference, period reference, and guidance probe
now expect `INFO`. The `Ac_cdc08` wording probe moved to the `spi_device` TX
FIFO pointer, the only remaining row that carries it.

How the fixes work:

- Connectivity resolves a capture condition that is not itself a flop through
  continuous assigns, guard-aware `always_comb` drivers (assignment RHS plus
  `if` conditions and `case` selectors), and child output ports, down to
  flops. Any other leaf (an input port, a constant-only driver, an
  unmodelled statement) leaves the condition unresolved. The condition
  qualifies when that cone has at least one synchronizer stage >= 2 from
  the capture's source domain, and every other flop in the cone is in the
  destination domain and receives no crossing.
- When a clock port has no parent net, the lazily created source is shared
  by every consumer whose furthest upstream transparent alias (port
  connections and plain assigns, never gates, muxes, or dividers) is the
  same. If an existing clock net is found on that walk, its source is
  reused. The source keeps the first consumer's path as its name.

The SoC CDC report goes from 371 to 364 crossings (5 violations, 343
cautions, 16 infos). Every change from the 371-row report:

- Removed (7): the 2 `spi_host` rows above; 4 `aes` `prim_sync_reqack_data`
  rows, because `clk_i` and `clk_edn_i` are both `clk_main_aes`; and the
  `Ac_cdc02` caution `sram_ctrl_main.nonce_q -> ram1p_ram_main.u_lfsr.lfsr_q`,
  because `clk_main_secure` and `clk_main_infra` are both `clk_main_root`
  (`clkmgr.sv:389-395`).
- Violation to `INFO` qualified transfer (10): 5 `pwrmgr` control fields, 4
  OTP KDI keys/nonces, and `pwrup_cause_o`.
- `INFO`/`CAUTION` `Ac_cdc01` to `CAUTION` `Ac_cdc03` (19): req/ack and 2FF
  synchronizers in `alert_handler`, `clkmgr`, `flash_ctrl`, `lc_ctrl`,
  `otp_ctrl`, `pwrmgr`, `spi_host`, and `sram_ctrl`. Their auxiliary-clock
  ports (`clk_edn_i`, `clk_kmac_i`, `clk_dst_i`) used to be private auto
  domains. They are now the same root as other synchronizers between the same
  pair of domains, so the existing pair-level reconvergence review applies.
  The 371-row report already had 34 handshake rows classified this way.
- Sync label `two_ff` to `handshake` (8): the `spi_host` async-FIFO Gray
  pointer synchronizers, still `CAUTION` `Ac_cdc03`. Now that both FIFO
  clocks resolve, the opposite-direction pointer pair matches the handshake
  pattern.
- Domain name only (127): the 16 domain names on these rows map onto 6
  domains, each checked against `top_earlgrey.sv` and `clkmgr.sv`. The report
  lists 49 domains, down from 88, counting domains with no crossing. For example,
  `clk_main_infra`, `clk_main_secure`, `clk_proc_main`, `clk_main_timers`,
  and `rv_plic.clk_i` are all `clk_main_root`; `clk_io_div4_infra`,
  `clk_io_div4_timers`, and `clk_io_div4_secure` are all `clk_io_div4_root`.

Nothing was added. Conn reports are unchanged. CDC SVA assertions go from
501 to 490 with the removed crossings. CDC time is 1.3 s.

With a period SDC, the timed run also reports 5 `Setup_port01` infos (data
inputs without `set_input_delay`); the period probe now excludes such
SDC-coverage findings from its classification comparison.

### Floating-input check (December 1)

The default input-driver check added no findings on aes, hmac, uart or
top_earlgrey. The SoC connection and CDC reports retained all 97,726 edges
and 368 crossings. Three Verilator mutants (unassigned variable, floating
wire and implicit-net typo) each gained a native `UNDRIVEN_INPUT` finding.
The public catalog reached 249/249 and the structural catalog passed 197/197.

### Generate-scope resolution (December 1)

All 368 CDC findings retained their rule, severity, source locations and
clock domains. Of these, 96 changed only the source and destination names:
64 in `adc_ctrl_core.sv:245` (`gen_filter_sync`), 16 in `pinmux.sv:410`
(`gen_wkup_detect`), and eight each in `sysrst_ctrl_combo.sv:132,311`
(`gen_com_det` and `gen_combo_act`). In every changed field, the previous
`genblkN` was replaced by its RTL loop label with the same index N. The
97,726 connection rows were identical.

### Interface and operator dependencies (December 1)

The SoC gained 14,469 approximate, unranged rows. Removing 123 duplicate
rows left the same endpoint pair and kind available for each removal. The
result has 112,072 connections, unchanged diagnostic counts and 368 CDC
crossings. An independent elaborated-RTL dependency trace matched all but
one added row automatically. The remaining USB address path is explicit
in `usbdev_usbif.sv:240–243,307,313`: the address comparison drives the
indexed endpoint-done bit. The row ledger retains the RTL steps for each
addition in the fault-injection archive.

The five new sample entries have RTL references in the connection-sample
golden. These rows report combinational structure. For example,
`pinmux_reg_top.sv:20749,22254` connects byte enable through write error to
a read enable, while the legal bus protocol excludes concurrent reads and
writes. None of the added rows claims an exact bit mapping.

### Qualifier wrappers (December 1)

The six function, task, loop, hierarchical and input-mask reproductions
retain both crossings as a two-flop synchronizer and a qualified data
capture. OpenTitan retained all 368 CDC findings and 112,072 connection
rows, with zero additions, removals or reclassifications.

### Input delay coverage (December 1)

Without SDC, the CDC and connection rows were identical. With the period
SDC, 373 findings became 375, adding two `Setup_port01` information rows.
The pinmux samples `mio_in_i` via the pad ring into `tap_strap_q`
(`pinmux_strap_sampling.sv:91–94,145`). The AST entropy request feeds
`edn0_edn_req[2]` (`top_earlgrey.sv:657`), reaching the EDN arbiter mask
through its request logic (`prim_arbiter_ppc.sv:70–104`). Neither input has
an input delay in the period SDC. The eight CDC violations are unchanged.

### Self-clearing pulses (December 1)

The one-shot mutant gains one `Ac_cdc01a` caution over its XOR-toggle
control with a 2 ns source and 10 ns destination clock. Reversing the
clocks or omitting the periods retains the synchronized-level result.
Earlgrey retained the same 112,072 connection rows and 368 untimed CDC
rows. The period probe retained 375 rows.

### Unpacked arrays and blocking overwrites (December 1)

Against the 112,072-row operator baseline, the integrated conn run produced
128,079 rows. The elaborated RTL audit checked all 14,892 added direct rows
and 1,242 added approximate rows. Of 127 removed rows, 103 had overstated
the surviving bit range. For instance, `tlul_rsp_intg_gen.sv:48–50` replaces
integrity fields after copying the response. The other 24 coarse rows gave
way to positional evidence. The per-row ledger and RTL evidence are in the
fault-injection archive.

All four zero-width mismatch gaps disappeared, including the two Ibex
`imd_val` assignments and the nested timer compare register pattern in
`rv_timer.sv:64`. No new connectivity errors were reported. The sampled
IDs were unchanged relative to the operator baseline. Independent review
identified two masked operator paths inherited from that baseline; their
functional verdicts were corrected before rerunning the annotation gate.

### Opt-in SPI firmware clock mode (December 1)

Adding [the firmware-mode constraints](../../bench/opentitan/constraints/spi_device_fwmode.sdc)
to the stock period SDC changes 375 CDC rows and eight violations to 373
rows and seven violations. The TX pointer and RX timer no longer cross
clocks in this mode. Four SPI Gray-pointer synchronizer rows are reclassified
as reconvergence cautions. All six changed rows belong to `u_spi_device`.

The probe pins the functional mux, scan bypass and clock gate at
`spi_device.sv:492–515`. With a missing setting, opposite selection or
closed gate, the TX pointer violation remains. The stock period and untimed
reports are identical to their pre-feature results.

### Final operator and port verification (December 1)

Earlgrey reports **126,141 connection rows**, zero connectivity errors,
8,464 warnings and 25,465 positional-flow gaps. The corresponding
pre-qualification build that already included unpacked arrays reported
128,079 rows. The only differences were unranged approximate connections.

| Change from the array build | Rows | Evidence |
| --- | ---: | --- |
| Added inline port dependencies | 2,942 | Matched by endpoint and kind against independent replay of elaborated pin bindings and register write or scan qualifiers. |
| Added AES/CSRNG S-box enable and acknowledge dependencies | 80 | `aes_key_expand.sv:209–217,398–418` and `aes_sub_bytes.sv:36–68`; the buffered encodings 011 and 100 yield opposite results at the comparison input (`aes_pkg.sv:144–145,322–323`). |
| Withheld paths masked in the independent binary analysis | 3,793 | Includes the mutually masked pinmux read strobe and the shadow Ibex stall path. |
| Withheld paths without an independently established local binary effect in the original audit | 1,160 | Includes both SPI host address-to-error returns. The routed address can only name the one-word window; widening each window by one aligned word restores both rows. |
| Withheld paths with a local pin witness | 7 | The USB indexed endpoint-done path and six register-adapter feedback paths in AON timer and lifecycle TAP remain outside the bounded producer/caller proof. |

The final report retains 9,509 of the 9,516 independently witnessed local
operator pairs. The structural report does not prove global sequential
reachability. The reproducible connection sample has 20 confirmed, zero
contradicted and zero unresolved entries. All 41 required SoC connection
checks and seven forbidden-pair checks pass. The HMAC socket probe checks
the low 107 bits of its flattened 214-bit port.

The stock CDC report has 368 crossings (eight violations, 344 cautions,
16 information findings). The period SDC has 375 crossings. Adding the
opt-in firmware clock-mode constraints gives 373 crossings and seven
violations. Removing a required constraint, selecting scan, choosing the
opposite clock or closing the gate retains the pointer violation.

### Request-hold assertions and open-clock tracing (December 2)

The default Earlgrey CDC reports retain all 368 stock and 375 period-SDC
rows. With SVA enabled, the request-hold check adds one assertion on AES
and six on Earlgrey. All existing assertion IDs are preserved. The two
targets link 3 and 496 assertions respectively, and the benchmark gates pass.
