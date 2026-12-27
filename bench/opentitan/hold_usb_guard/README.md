# USB TX phase and SE0 pinflip one-edge guards

Use the [pinned OpenTitan checkout and filelist](../README.md), Python
3.10+, and Yosys with Slang. Run from the repository root.

```sh
python3 -B bench/opentitan/hold_usb_guard/test_guard.py
python3 -B bench/opentitan/hold_usb_guard/guard.py --output build/usb-guard \
    --report bench/opentitan/results/top_earlgrey/cdc/cdc_report.json
```

Omit `--report` to generate the independent reference only. Use a fresh
output directory for a new RTL revision. The extractor reuses an existing
`net.json` there.

## Population

The extractor checks `sources.sha256`, elaborates flattened Earlgrey RTL,
and enumerates two independent single-edge populations before reading any
checker report:

1. **USB TX phase guard (`usb_tx`)**: All 20 named FF banks under
   `u_usbdev.usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_tx.` against the 13
   `clk_io_div4` configuration sources (`u_phy_config_eop_single_bit.q`
   and `u_iso_iso_0..11.q`): 260 pairs total.
2. **USB SE0 pinflip symmetry (`usb_se0`)**: Both named FF banks under
   `u_usbdev.usbdev_impl.u_usbdev_linkstate.filter_se0.` against
   `u_usbdev.u_reg.u_phy_config_pinflip.q`: 2 pairs total.

| Group | Proof | Pairs | Interpretation |
| --- | --- | ---: | --- |
| usb_tx | blocked | 78 | All 6 banks (`byte_strobe_q`, `data_shift_reg_q`, `oe_q`, `oe_shift_reg_q`, `se0_shift_reg_q`, `usb_se0_q`) agree at this edge. |
| usb_tx | open | 104 | 8 banks have structural paths. The SAT control witnesses a change at `state_q` for the source group. |
| usb_tx | absent | 78 | 6 banks have no structural path from these 13 sources. |
| usb_se0 | split_sensitive | 2 | Both `stored_value_q` and `stored_vector_q` can change if DP and DN observe different pinflip selects. |

## Proof boundary

For `usb_tx`, every path into the 6 blocked banks enters through
`pkt_start_i` (asserted at `bit_phase_q == 1`), while all 6 banks only
update under `bit_strobe_i` (asserted at `bit_phase_q == 2`).
[tx_miter.sv](tx_miter.sv) compares two copies with shared pre-edge FFs
and shared RTL `'x'` resolution:

* With `force_strobe = 0`, SAT proves `diff_any_blocked == 0` across all
  6 blocked banks simultaneously, while witnessing `diff_pkt_start == 1`
  and `diff_state == 1` (open bank).
* With `force_strobe = 1`, forcing `bit_strobe_i` high simultaneously
  sensitizes all 6 blocked banks (`diff_all_blocked == 1`, `tx_overlap.json`).

For `usb_se0`, every shared leaf in the `filter_se0` cone is verified to
be a local `clk_48mhz` `$aldff` with matching clock and asynchronous load.
[se0_miter.sv](se0_miter.sv) proves `diff_any == 0` across `pinflip = 0`
and `pinflip = 1` while witnessing `diff_dp == 1` on `usb_dp_i`
(`se0_pinflip_sens.json`).

The same miter compares a third copy with both coherent observations.
The extractor checks that two scalar muxes swap DP and DN using the
same pinflip FF. Only the DN select in the third copy gets a separate
sample. The pre-edge FF state and any don't-care choices stay shared.
For each select pair, `01` and `10`, SAT finds a state where both
receiver D values differ from both coherent observations. The witnesses
are `se0_split_01.json` and `se0_split_10.json`. Each has
`diff_any = 0` and `split_both = 1`.

`--report` flags a single-edge exclusion of either split-sensitive
pair as `false_exclusion` under this arrival model. The witnesses
establish sensitivity at one edge. They do not establish that the state
is reachable from reset or that the routed design has this skew.
