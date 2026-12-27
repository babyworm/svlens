# Earlgrey USB register reset and capture

The [108 pairs](cases.csv) cover three USB source registers crossed
with all 36 endpoint stall, ready and pending bits. They come from the
RTL hierarchy in [pinned OpenTitan](../README.md) at
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. The extractor reads
neither a CDC report nor the expected labels.

## Two checks at a peripheral clock edge

Both checks disable software writes through `u_usbdev.u_reg.reg_we=0`.
They use the real address decoder, hardware write logic and FF data
inputs. The source FFs run on `u_usbdev.clk_usb_48mhz_i`. The CSR FFs
run on `u_usbdev.clk_i`. No USB pin or source reset assumption is needed.

* **Free start.** Two copies share the same arbitrary CSR state,
  `setup_received`, `set_sent`, `event_link_reset` and register interface.
  Each query varies just one source word. A `sensitive` pair has a witness
  with different D values. An `independent` pair has no such assignment
  for this cut. All 108 queries give the same answers for unrestricted
  4-bit endpoint IDs and for IDs 0 through 11. Witnesses use valid IDs.
* **From reset.** Assert `u_usbdev.rst_ni` low, release it and keep writes
  disabled from release onward. The extractor checks active-low
  asynchronous loads of zero on all 36 FFs, including their clock and
  reset aliases. The CSR reset shares a wire with `u_rv_timer.rst_ni`.
  SAT proves the joint step from 36 zero Q bits to 36 zero D bits with
  all other inputs free. By induction each destination stays zero
  (`receiver_zero`). This concerns the receiver value. An asynchronous
  write enable can still toggle.

| Varied source | Stall 0–11 | Ready 0–11 | Pending 0–11 |
| --- | ---: | ---: | ---: |
| `event_link_reset_q` | 0 | 12 | 12 |
| `in_ep_current_o` | 0 | 12 | 0 |
| `out_ep_current_o` | 12 | 12 | 12 |

The table counts sensitive pairs with a free start. The 36 other
pairs provide negative controls. In `usbdev.sv` lines 453–485 and
659–663, hardware can clear stall and ready. The pending write data
is ready OR pending, so the inductive step needs ready as well.
A setup or link event can set pending when ready starts high.

## Replay

Prepare the checkout and filelist as described in the parent directory.
Use Python 3.10+ and Yosys with Slang from the repository root.

```sh
b=bench/opentitan/hold_usb_receiver
python3 -B "$b/test_receiver.py" -v
python3 -B "$b/receiver.py" --output build/usb-receiver
diff -u "$b/cases.csv" build/usb-receiver/results.csv
(cd build/usb-receiver && yosys -Q -s prove.ys)
```

The script checks the reviewed files in `sources.sha256` and elaborates
the full filelist by default. Optional `--net PATH` accepts a trusted
flattened Slang JSON from that checkout. Verify its provenance separately.
Keep upstream licenses with any shared netlists.

* `write.json` allows a software write at 0x28 from zero. It sets all
  12 stall bits. `pend.json` keeps writes off but initializes all ready
  bits high. All 12 pending bits can then rise together.
* `<port>_<lane>.json` gives a free-start witness for each of the 72
  sensitive pairs. Compare `d` and `other` at the indicated bit. Lanes
  0–11 are stall, 12–23 ready, and 24–35 pending in endpoint order.

Join reports by the full `source,dest` names. Count missing pairs only
within this selected matrix. These are one-edge digital influence and
conditional reset labels. They do not establish full-chip reachability,
a hold violation, physical timing or an effective synchronizer. The
[source-side experiment](../hold_usb_idle/README.md) checks separate
USB idle conditions.
