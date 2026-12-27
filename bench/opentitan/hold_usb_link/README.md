# Earlgrey USB status and event senders

The [six labels](expected.csv) describe five sender/receiver pairs.
A label applies only to the listed sender bits. The two event words
can change even though the sole bit feeding the reset pulse stays zero.

The `settled` rows use the USB premises from the
[post-reset experiment](../cdc_audit/top-earlgrey-postreset.md).
Start with overlapping system and USB resets. From the first release
keep `u_usbdev.u_reg.reg_we=0` and USB J at the device inputs
(`cio_dp_i=1`, `cio_dn_i=0`, `cio_d_i=1`). The `vbus_low` row additionally
requires `u_usbdev.cio_sense_i=0` from release. This is a separate
digital input scenario. No electrical bus or board model is assumed.

| Sender | Result |
| --- | --- |
| Frame number | All 11 bits retain any starting value while the receiver emits no packet-end pulse. |
| Device address | All 7 bits remain zero after reset. The hardware clear may occur on any cycle. |
| Event synchronizer stage 2 and delayed sample | Bit 3 stays zero in both. Bit 4 can rise on the second and third system edges respectively. |
| Link state | A high VBUS sense changes the state from disconnected to powered on USB edge 9. Continuous low sense keeps it disconnected. |

The [extractor](usb_link.py) first reruns the
[USB ingress proofs](../hold_usb_idle/README.md) on the same flattened
RTL. These establish frame retention and `link_reset_o=0`. It checks
the destination lane mapping, asynchronous load values and clock domains
without reading a CDC report. The pulse D pin has a bitwise AND and an
inverter on lane 3. SAT also proves its exact equation with all other
event lanes free.

The [miter](miter.sv) uses the original D inputs. All tracked bits load
zero on their respective resets. The retention steps check D independently
of which clock advances. For the positive VBUS transition, two USB edges
sample the sense input, six more update the filter, and the next updates
the FSM. System clock ticks remain arbitrary. The `changes` label denotes
a possible sender transition. It makes no claim about capture timing.

## Status sampling lanes

The [14 status lanes](status.csv) come from the pinned RTL. Each lane
goes directly through two distinct positive-edge FFs to a USBSTAT
field. Frame occupies bits 0 through 10, link state bits 11 through 13.
The CSV indexes the local field bits, not the full CSR read data.
The extractor rejects aliases, bypasses, swapped lanes and data muxes.

Both source banks use `clk_usb_48mhz_i` and `rst_usb_48mhz_ni`. Both
destination stages use `clk_i` and `rst_ni`. The latter reset aliases
`u_rv_timer.rst_ni` in the flattened top. These asynchronous resets load
zero when low. Each stage samples every passing local clock edge when
out of reset. The connectivity check does not establish that the SoC
clock gates pass any particular edge or that the word arrives coherently.

## Replay

Prepare the [pinned Earlgrey filelist](../README.md) at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Put Yosys with Slang on PATH
and run from the repository root.

```bash
python3 -B bench/opentitan/hold_usb_link/usb_link.py --output build/usb-link
python3 -B -m unittest discover -s bench/opentitan/hold_usb_link
```

The output includes `usb_link.csv`, the prerequisite proofs under
`ingress/`, the extracted circuit, and seven local SAT proofs. Replay
`yosys -s prove.ys` in the output directory. The `power` and `disconnect`
WaveJSON traces start from the checked reset values. The `write`,
`clear` and `link_reset` controls exercise individual interfaces at one
edge. A software write can program the address, a hardware clear can
change an already programmed address, and an incoming reset event can
make the first synchronizer stage high.
