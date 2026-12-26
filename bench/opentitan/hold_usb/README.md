# USB packet engine sampling on adjacent edges

In the pinned OpenTitan tree, the EOP setting enters the packet engine
through usbdev.sv line 552 and usbdev_usbif.sv lines 271–276. The register
comment calls this quasi-static. This experiment permits a change at the
engine input and does not assume the comment is enforced.

Run from the repository root after [fetching OpenTitan](../README.md)
at ed044fc9760bdf9fc075d0015ba1db07fa075355 with Yosys and Slang on PATH.

```sh
python3 -B bench/opentitan/hold_usb/prove.py build/earlgrey-usb
python3 -B bench/opentitan/hold_usb/test_usb.py
```

The first check elaborates the 12-endpoint packet engine. SAT compares
two copies with the same arbitrary pre-edge register values and other
inputs. Only cfg_eop_single_bit_i differs. The receiver validates the line
at phase 1 and asserts the transmit bit strobe at phase 2 (usb_fs_rx.sv
lines 224–225). The transmitter requires the strobe for byte_strobe_d
(usb_fs_tx.sv line 266). The two D values cannot differ at this edge.
Removing that one strobe condition must give a defined counterexample.

The [clocked test](capture.sv) starts from reset and applies the same
packet sequence to both engines. On step 323 one engine drops the EOP
setting. The two tx_pkt_start bits already differ. On step 324 the
original byte_strobe_q values still match and the modified ones differ.
On step 325 both designs show the effect through state. See labels.csv
and the two generated trace.vcd files.

This reference concerns a single register-to-register path. The later
effect remains real. Neither a software write at step 323 nor the timing
of asynchronous inputs is established by this check. The generated
variant is a positive control, separate from the original RTL.
