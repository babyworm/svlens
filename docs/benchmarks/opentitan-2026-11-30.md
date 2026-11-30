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

The PWM register-to-synchronizer path still yields no crossing.
A reduced fixture with the same shape yields no crossing even when the net is
written with `assign`, while the same design with plain vector ports does.
CDC source resolution therefore does not yet follow packed-struct fields such
as `reg2hw.*` through module ports; restoring the net was necessary but not
sufficient for that path. The plain-vector control also classifies a pure
concatenation before the synchronizer as `Ac_cdc02` combinational logic,
which needs separate review.
