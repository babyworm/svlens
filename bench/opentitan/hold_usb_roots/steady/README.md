# Earlgrey USB data-hold under continuous clocks

After a warmup of 18 IO periods, the first system sample after USB rise
15 sees 15 or 16 completed USB updates. The preceding sample saw 13 or
14. This bound allows arbitrary divider ACK history. Six low VBUS samples
then six highs force a different word into FF1. Five highs followed by a
low leave it unchanged in the same interval.

This conditional result concerns `u_usbdev.usbdev_impl.u_usbdev_linkstate.link_state_q[2:0]`
and `u_usbdev.cdc_usb_to_sys.u_sync_1.q_o[13:11]` in `top_earlgrey`.
It leaves whole-chip CAUTION-987 unproven. A particular startup must
reach and sustain the operating mode below. The [receiver traces](../receiver/README.md)
have explicit responses at the boundary of the extracted circuit.
The proof makes no physical timing or consumer failure claim.

## Conditions

Keep the following conditions from the start of warmup through the
17th raw USB rise after warmup. Count those post-warmup rises from U1.

* MAIN, IO and USB run continuously with periods M, I and U, where
  `0 < M < I` and `2I <= U <= 3I`. Use clean high and low phases.
  IO rises never coincide with USB or MAIN rises. The ideal periods
  96/100/200 and measured AST periods 10000/10416/21112 ps qualify.
  A clock domain name alone supplies no period or phase.
* Scan is Off (0101). MAIN root enable stays high. AON POR, power
  manager fast reset, clock manager IO/4 POR and both USB device
  leaf resets stay deasserted. Clock manager and USB register writes
  are disabled. The proof leaves the power FSM's next request free.
* Three CSR bits start at their power-on values. The IO/4 and USB
  peripheral clock enables are both 1. The VBUS sense override enable
  is 0. An earlier reset with no subsequent writes suffices. Disabling
  writes only during observation cannot establish the starting values.
* DIO[13] supplies VBUS at U1 through U12. Later samples and the
  initial filter, link and receiving FF values can be arbitrary binary
  values.

## Why the bounds hold

[Extraction](extract.py) checks the actual FF connections, polarities,
loads and two low-phase latches per branch. [The control equations](controls.smt2)
check the combinational logic between them. The divider's IO POR settles
after two IO rises. From any phase a generated rise takes at most four
more IO rises. Subsequent rises are two to four IO periods apart even
if the step request changes on every IO rise.

The IP clock request can change only at a generated rise. If it drops,
two MAIN rises would propagate the zero to MAIN enable before the next
generated rise, contradicting the operating mode. This argument applies
to the intervals preceding capture. The request may even drop on
the last system edge. Its gate was already open for that sample.

USB POR settles within 2U. By 6I both branches have a valid request.
Two more rises per branch settle their enables. A low phase then lets
both latches pass the next rise, by `6I + 3 * 4I = 18I`. The worst
system gap is 4I, at most two USB periods. [The timing queries](timing.smt2)
place the two adjacent system samples strictly between U13 and U17.

The [runner](steady.py) advances the actual extracted D pins through
16 USB rises. With six highs the link is 000 after U13 and U14, 001
after U15 and nonzero after U16. Both digital flags `late` and `changed`
are 1. With five highs and U12 low, all four words and both flags are 0.

## Word changes and single bits

With P and C the adjacent passed system rises surrounding U15, the
timing bounds admit (13,15), (14,15) and (14,16) completed USB updates.
The pair (13,16) needs more than two USB periods. P stores the word
in FF1 and clears the change flag. At C, `late` records any intervening
word transition and `changed` compares the current word with the
value at P. [The expected queries](expected.csv) cover both flags in
each of the three windows.

In the (14,16) window the six-high projection admits both of these
link values with scan Off, no CSR writes and override disabled.

| U14 | U15 | U16 | Word late / changed | Bit 0 late / changed |
| --- | --- | --- | --- | --- |
| 000 | 001 | 010 | 1 / 1 | 1 / 0 |
| 000 | 001 | 001 | 1 / 1 | 1 / 1 |

A monitor that compares endpoints alone misses the first bit-0
transition. The word proof cannot establish a change at every bit.
The timing queries and input histories are checked separately.
A satisfiable history can depend on free boundary inputs. No whole-chip
reachability follows from it.

## Reproduce

Use Python 3.10+, Yosys with Slang, Z3 and the [pinned checkout](../../README.md)
at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Supply a trusted
[dut.v from hold_usb_clocks](../../hold_usb_clocks/README.md). The runner
checks its source filelist manifest and records the supplied DUT digest.
The reviewed Yosys 0.72+34 build emitted SHA-256
`9d214fcd60ea726b33657096e43af11c14690db57d70337734a3b2960bf344e7`.

```sh
b=bench/opentitan/hold_usb_roots/steady
out=build/usb-steady
python3 -B "$b/steady.py" --dut build/usb-clocks/dut.v --output "$out"
diff -u "$b/expected.csv" "$out/observed.csv"
USB_STEADY_NET="$out/net.json" python3 -B -m unittest discover -s "$b" -v
```

Choose a new output directory. The clock arithmetic tests also run without
a netlist. The optional netlist tests bypass an enable stage, change a
reset value, reroute a receiver lane and hold the override enabled.
