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

## Replay

Prepare the [Earlgrey filelist](../README.md) at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Put Yosys with Slang on PATH
and run from the repository root.

```bash
python3 -B bench/opentitan/hold_usb_idle/usb_idle.py --output build/usb-idle
python3 -B -m unittest discover -s bench/opentitan/hold_usb_idle
```

The [extractor](usb_idle.py) checks the [RTL hashes](sources.sha256),
flattens Earlgrey, verifies the shared clock, reset and receiver boundary,
and keeps the real D and asynchronous load values. The test uses no
svlens report. The output contains `usb_idle.csv`, `dut.json`, the miter,
four WaveJSON witnesses and a Yosys log. Run `yosys -s prove.ys` from
that directory to repeat the checks.
