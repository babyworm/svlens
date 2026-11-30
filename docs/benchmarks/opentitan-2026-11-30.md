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
2 `Ac_cdc02`, 6 Ac_cdc01 infos/cautions, and 14 `Ac_cdc01` violations:

- 5 `pwrmgr` `control_*` fields into `pwrmgr_cdc.slow_*_o`: false positives.
  The capture is qualified by `slow_cdc_sync`, a `prim_pulse_sync` output.
  The bundled-data check only accepts a synchronizer flop as the qualifier,
  not a combinational output port of a pulse synchronizer.
- 2 `aon_timer` synchronized interrupts into `rv_plic` gateways: structurally
  real (the PLIC samples `intr_src_i` without a synchronizer; OpenTitan treats
  interrupts as quasi-static levels).
- 4 `otp_ctrl` KDI key/nonce into `flash_hw_if` scrambling keys and 2
  `spi_host` packer data into the RX async FIFO storage: need review; the
  FIFO destination domain (`clk_core_i`) looks wrong for a write-side storage.
- 1 `spi_device` TX FIFO pointer into `fwmode`, whose clock is the muxed
  `sram_clk`: needs review.

With a period SDC, the timed run also reports 5 `Setup_port01` infos (data
inputs without `set_input_delay`); the period probe now excludes such
SDC-coverage findings from its classification comparison.
