# USB receive idle on Earlgrey

The IN and OUT endpoint IDs (4 bits each) and frame number (11 bits)
retain any starting value at a 48 MHz edge if USB reset stays inactive
and the receiver emits no packet-end pulse. A J sample by itself is
insufficient. A packet already in progress can still finish.

## Two different conditions

* **J since reset.** At `u_usbdev.usbdev_impl` the receive pins
  `usb_dp_i=1`, `usb_dn_i=0`, `usb_d_i=1` describe J after the I/O mux.
  Starting with `rst_usb_48mhz_ni` asserted, keep these levels from
  release onward. The [miter](miter.sv) proves the receiver cannot
  recognize a packet. The low bit of both line samples and every symbol
  in the six-symbol history stays zero. The sync pattern requires a K,
  so `packet_valid_q` stays low and `pkt_end_o` stays low.
* **No packet completion.** For a shorter interval, require
  `u_usbdev.usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_rx.pkt_end_o=0` at every
  source edge. This contract allows arbitrary PHY input values. The three
  retention proofs leave the endpoint IDs, frame, and all other registers
  free. The result excludes USB reset, mode entry and mode exit.

The [expected results](expected.csv) include reset initialization, one
inductive step, three independent retention proofs and four witnesses.
Each `pending_*` witness starts with J at the pins and an arbitrary
receiver history. The packet ends and the named register changes. The
`reset` witness changes all three registers without a packet-end pulse.
These are one-edge counterexamples to weaker assumptions. They establish
neither full-chip reachability nor a silicon timing failure.

## USB reset events across two clocks

A separate proof covers `u_usbdev.event_link_reset_q`. Its output reaches
24 register pairs for the 12 endpoint ready and pending bits. Assert
both `rst_usb_48mhz_ni` and `rst_ni` low together before the interval,
then keep the USB receive pin `usbdev_impl.usb_dp_i` high from release
onward. The USB reset detector cannot see SE0 with D+ high. The other
receive pins and all remaining registers are free.

The extracted `event_dut` exposes the seven state bits in this order.

| Bit | Register | Clock |
| --- | --- | --- |
| 0 | SE0 filter value | USB |
| 2:1 | Link reset detector state | USB |
| 3, 4, 5 | System synchronizer stages 1, 2 and delayed sample, each at lane 3 | System |
| 6 | `event_link_reset_q` | USB |

All seven asynchronous load bits are zero. From that state all seven D
inputs stay zero, so the result holds for any order of the two clocks.
Only the induction step assumes the all-zero state.

The two controls show why both resets matter. With a previous event in
system stage 2, `stale_system` can raise `event_link_reset_q` while the
link detector is clear. With a pending USB reset, `stale_usb` can load
system stage 1 while D+ is already high. These witnesses start from
arbitrary state at the interval boundary.

## Cold start at the USB device pins

The [ingress proof](ingress.sv) starts before the I/O synchronizer and
pin-swap mux. Assert both local resets together. From the first release
hold `u_usbdev.cio_dp_i=1`, `cio_dn_i=0`, `cio_d_i=1` and
`u_usbdev.u_reg.reg_we=0`. The extractor also checks that the system
reset is the same net as `u_rv_timer.rst_ni`. The USB and system clocks
may advance independently. The model allows either reset to release first.

The reset values of `pinflip` and `rx_differential_mode` are zero. The
actual CSR logic keeps both zero without software writes. The receiver
uses the single-ended pins. D− stays low through both input stages,
so the receive history cannot contain a K symbol. The differential
sample history is unrestricted.

D+ at the receiver is still low on the first two sampling edges. The two
synchronizer stages start at zero and capture the external J in order.
Before the first stage rises, the SE0 filter history is empty. Until the
second stage rises, only the newest sample can be set. Once D+ is high
the filter cannot receive another SE0 sample. It needs six consecutive
samples to report SE0. The induction covers the receiver history,
synchronizer stages, filter and link reset state together.

These checks prove `usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_rx.pkt_end_o=0`
and `usbdev_impl.link_reset_o=0`. Both are derived outputs. No internal
PHY input or pin-swap select is fixed. Keep the separate
[split pinflip checks](../hold_usb_guard/README.md) when using these
results. A pin-swap write can change the mux select (`write_pinflip`).
An uncleared filter can report SE0 during synchronizer startup
(`stale_filter`). Both controls are local one-edge witnesses.

## Replay

Prepare the [Earlgrey filelist](../README.md) at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Put Yosys with Slang on PATH
and run from the repository root.

```bash
python3 -B bench/opentitan/hold_usb_idle/usb_idle.py --output build/usb-idle
python3 -B -m unittest discover -s bench/opentitan/hold_usb_idle
```

The [extractor](usb_idle.py) checks the [RTL hashes](sources.sha256),
flattens Earlgrey, verifies the clocks, resets and receiver boundary,
and keeps the real D and asynchronous load values. The test uses no
svlens report. The output contains `usb_idle.csv`, `dut.json`, the miter,
eight WaveJSON witnesses and a Yosys log. Run `yosys -s prove.ys` from
that directory to repeat the checks.
