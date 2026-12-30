# USB clock startup and divider feedback

The first IO/4 rising edge comes on **IO edge 4** after AON power-on
reset (POR) releases. With the IP request and both software enables high,
the first system edge through both gates comes on **IO edge 20**.
These are local clock checks. USB status FF1 can still be in reset.

## Run

Use Python 3.10+, Icarus Verilog and the [OpenTitan setup](../README.md)
at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Generate the generic
primitives first. The runner checks [source hashes](sources.sha256)
and compiles directly from the local Apache-2.0 checkout and generated files.

```sh
b=bench/opentitan/hold_usb_roots
python3 -B -m unittest discover -s "$b" -v
python3 -B "$b/usb_roots.py" --output build/usb-roots
python3 -B "$b/usb_roots.py" --check build/usb-roots
```

Use a new output directory or omit `--output` for a temporary run.
Each profile produces a log and a debug VCD. The read-only `--check`
validates the two logs against [expected.csv](expected.csv) with
Python alone. It checks edge indices, ordering and completion. The VCD
is for inspection. The tests reject early POR release, omitted synchronizer
stages, shifted or missing edges and incomplete logs. Three wiring
mutants bypass IO reset synchronization, feed the raw ACK directly to
the divider or block peripheral clocks.

## Deriving the labels

[The replay](roots.sv) asserts reset, releases it and sends 38 AON
pulses. POR takes two synchronizer edges, three filter edges and 33 edges
for a counter comparing the previous value with 32. Then the replay sends
32 IO pulses, with a USB pulse after each even IO pulse. Each domain
counts from one. Times encode order only. A final asynchronous reset
clears the circuit during a high divider phase, outside the event counts.

* IO POR releases on edge 2. The divider counts on 3 and rises on 4.
  Divided POR releases on the second divider rise, IO 8. The root and
  software enable synchronizers finish on IO 16. The root latch waits
  for the low phase. USB POR releases on USB 2, both enables rise on
  USB 4, and USB edges 5 through 16 pass in both profiles.
* `asic_off` holds bypass ACK at 0101. The divider toggles every second
  IO edge. System edges pass on IO 20, 24, 28 and 32.
* `ack_pulse` drives 1010 for IO 9 through 20 at the digital top input.
  The ungated divider samples the change on IO 12 and 16. The divider
  now toggles on every IO edge. The return reaches stages 1 and 2 on
  IO 22 and 24. System edges pass on IO 18, 20, 22, 24, 28 and 32.
  This is a control for the digital top. The pinned ASIC model ties ACK
  to the encoded Off state.

## RTL boundaries

Paths below are relative to `hw`. Functional scan is Off. The replay
uses the two-flop data path of the buffered bypass receiver, reset to
0101. It supplies the IP request and reset-default software enables as
constants and omits scan muxes and identity buffers.

* `top_earlgrey/rtl/autogen/chip_earlgrey_asic.sv` lines 1057 and 1119
  connect the ACK tied Off by `top_earlgrey/ip/ast/rtl/ast.sv` line 624.
  `top_earlgrey/rtl/autogen/top_earlgrey.sv` lines 1570–1575 and 1770–1809
  connect the clocks and resets.
* In `top_earlgrey/ip/rstmgr/rtl/autogen/rstmgr.sv` lines 75–80 and
  247–339, `ip/rstmgr/rtl/rstmgr_por.sv` feeds the IO, divided IO and
  USB POR synchronizers. The separate device resets at lines 434–451
  and 569–586 are outside this replay.
* In `top_earlgrey/ip/clkmgr/rtl/autogen/clkmgr.sv` lines 133–161,
  279–325, 406–433 and 493–520, the divider feeds the root and peripheral
  gates. See also `clkmgr_reg_top.sv` lines 229–252 and 307–330,
  `ip/clkmgr/rtl/clkmgr_byp.sv` lines 51–56 and `ip/prim/rtl/` files
  `prim_lc_sync.sv` lines 32–59 and `prim_clock_div.sv` lines 73–118.

For actual power requests, leaf reset release and FF1 samples, see the
[power-on replay](../hold_usb_clocks/README.md) and
[AST timing replay](../hold_usb_ast/README.md). The two profiles here
cannot establish full-chip boot reachability or a data-hold violation.
