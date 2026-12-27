# Keymgr one-edge KMAC interface guards

Use the [pinned OpenTitan checkout and filelist](../README.md), Python
3.10+ and Yosys with Slang. Run from the repository root.

```sh
python3 -B bench/opentitan/hold_keymgr_guard/test_guard.py
python3 -B bench/opentitan/hold_keymgr_guard/guard.py --output build/keymgr-guard \
    --report bench/opentitan/results/top_earlgrey/cdc/cdc_report.json
```

Omit `--report` to generate the independent reference only. Keep the
upstream lowRISC OpenTitan licenses and attribution with any
redistributed netlist.

## Population

For the two OTP partition 2 banks (`dout_gate_q`, `u_otp_ctrl_ecc_reg.data_q`)
and the LC keymgr diversification sender (`u_prim_flo_keymgr_div.q_o`),
the extractor enumerates every full named FF bank under `u_keymgr.`
directly from flattened Earlgrey RTL. It verifies `sources.sha256`,
distinct sender/receiver clocks, absence of sender support on receiver
clocks and asynchronous loads, and writes all 570 pairs to
`endpoints.csv` before reading any report.

| Proof | Pairs | Interpretation |
| --- | ---: | --- |
| blocked | 72 | All three final control gates agree at this edge. |
| open | 3 | `u_kmac_if.inputs_invalid_q` can sample live changes. |
| absent | 495 | No structural route was found from these sources. |

## Proof boundary

Every structural route from the three sources into `u_keymgr` passes
through `u_kmac_if.inputs_invalid_i`. For the 24 blocked receiver banks,
every D route passes through `u_ctrl.next_state`, `u_ctrl.data_valid_o`,
or `u_ctrl.error_o[2]`.

The extractor retains the real combinational cones of `kmac_if` and
`ctrl` with a single shared bus for pre-edge FF outputs and RTL
don't-care (`x`) literals. [The miter](miter.sv) compares two copies
with independent `invalid_in_a` and `invalid_in_b` values:

* With `early_done = 0`, SAT proves `next_state`, `data_valid_o`, and
  `error_o[2]` all agree across both copies because `u_kmac_if.valid`
  (`StTx`/`StTxLast`) and `u_kmac_if.done_o` (`StOpWait`/`StClean`/default)
  are mutually exclusive on `u_kmac_if.state_q`.
* Positive controls with `early_done = 0` verify that `inputs_invalid_d`
  still varies (`open` paths) and that `u_ctrl.op_ack`, `u_ctrl.next_state`,
  and `u_ctrl.data_valid_o` are each reachable.
* With `early_done = 1`, forcing early completion into `u_ctrl.kmac_done_i`
  sensitizes a same-edge difference on `u_ctrl.error_o[2]` (`overlap.json`).

Pre-edge FF outputs outside the cut (including KMAC interface registers
checked to have no source support on Q, clock, or reset) are held equal
across both copies. Reachability from reset, later cycles, physical
timing, and asynchronous reset changes between observations are outside
this experiment.

## Optional three-bit state check

Use the same pinned filelist to generate both checks in one elaboration.
Replay the second SAT script directly from the generated directory.

```sh
python3 -B bench/opentitan/hold_keymgr_guard/guard.py --cross-state --output build/keymgr-state
(cd build/keymgr-state && yosys -Q -T -s cross_state.ys)
```

[The second miter](cross_state.sv) compares two independent pre-edge
valuations of the same extracted combinational logic. The extractor finds
the three lanes of `u_keymgr.u_kmac_if.state_q` from the actual FF output.
Every other input, including RTL don't-care bits, can differ between the
two valuations. The second copy connects the real KMAC completion and
invalid signals to the controller without forcing early completion.

* Sharing the three state bits excludes simultaneous `valid_a` and
  `ack_b`. The two SAT controls show each signal can separately be high.
* Splitting those bits permits overlap. `split.json` records one pair of
  different state values. `cross_state.log` contains the proof and all
  three satisfying assignments.

This checks a Boolean exclusion at a single observation. The two
valuations have no temporal ordering. It establishes neither reset
reachability nor data-hold timing, and adds no whole-chip verdicts.
