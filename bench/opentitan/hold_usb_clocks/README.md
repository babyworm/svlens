# Earlgrey USB data-hold from power-on reset

The original power, clock and reset controllers can open both USB clocks
and release both leaf resets while the ROM response is pending. In that
trace a six-sample VBUS pulse changes both USB status FFs with CPU fetch
still disabled. This is a conditional digital witness for one crossing.
It supplies no whole-chip defect label or physical timing verdict.

## Reproduce

Use the [OpenTitan setup](../README.md) at
`ed044fc9760bdf9fc075d0015ba1db07fa075355` with generated generic
primitives and `filelists/top_earlgrey.f`. From the repository root,
use Python 3.10+, Yosys with Slang and Icarus Verilog on PATH. The
output directory must be new.

```sh
python3 -B -m unittest discover -s bench/opentitan/hold_usb_clocks
python3 -B bench/opentitan/hold_usb_clocks/usb_clocks.py --output /tmp/usb-clocks
diff -u bench/opentitan/hold_usb_clocks/expected.csv /tmp/usb-clocks/observed.csv
```

The runner checks the ordered filelist and source digest, elaborates
`top_earlgrey` with `SYNTHESIS`, and traces the selected outputs back
through FFs, latches and feedback. It keeps the write logic for USB RAM and
FIFOs. Only the needed lanes of packed buffers and muxes are retained.
Yosys checks the extracted circuit and emits `dut.v`. Icarus produces a
log and VCD for each row. The runner compares every strobe sample with
the VCD after checking the waveform independently. The labels require no
svlens report.

## Check existing waveforms

With only the 12 VCD files, run this read-only check. It uses Python and
the labels in this directory. It never reads the logs or runs a simulator.

```sh
python3 -B bench/opentitan/hold_usb_clocks/usb_clocks.py --check-vcd /tmp/usb-clocks
```

The reader expects Icarus's flat `replay` scope at 1 ps precision. It
groups changes by timestamp so the ordering of clock and Q lines within
a timestamp cannot alter a sample. It checks both polarities of the
USB and IO/4 clocks before the gates, gated levels and resets, then
checks FF1 against the old link value and FF2 against the old FF1.
Source and receiver updates outside their own rising edges fail.

Across the 12 rows, 192 USB and 104 system rising edges pass the gates,
including edges under reset. [The seven active intervals with a source
change](expected_windows.csv) give the previous system edge, every source
change and the next system edge as offsets from the window start. Use
scaled time units of 1,000 VCD ticks. Six intervals change FF1. In
`pause_io` the two changes at 2,927 and 4,127 land between system edges
2,529 and 4,529 with FF1 and FF2 staying zero. In `after`, FF1 returns
to zero on the final system edge. FF2 still holds 001 at the end.

The VCD-only check covers the observation window. It cannot validate
the preceding boot sequence, separate delta cycles at one timestamp or
establish the wiring of lanes that stayed constant. Only link bit 0
toggles in these traces.

## What the trace checks

The [gate replay](../hold_gate_replay/README.md) supplies IP enable and
reset requests. Here they come from `u_pwrmgr_aon`, its slow and fast
FSMs and the actual feedback from `u_clkmgr_aon` and `u_rstmgr_aon`.
No register state is deposited. AON runs from time zero. POR goes low
at time 5 and high eleven units after the third falling AON edge.

* Scaled periods are 48,000 for AON, 96 for main, 100 for IO and 200
  for USB, following 200 kHz, 100 MHz, 96 MHz and 48 MHz. The RTL divides
  IO by four. AST requests start the other raw clocks.
* Log markers `P`, `RU` and `RS` show `rst_sys_src_n[1]` (Domain0Sel),
  USB leaf reset and IO/4 leaf reset rising. Each leaf releases on the
  second ungated domain edge. The first four active system samples follow
  USB updates 4, 6, 8 and 10. Blocked boots must never release these resets.
* At time 3,120,221 the 4,800-unit observation starts. DIO[13] is low for
  six nominal USB periods, high for six (five in `short`), then low.
  Time is fixed even if clocks stop. In the running traces the filter
  asserts after U14 and drops after U20. The source
  `u_usbdev.usbdev_impl.u_usbdev_linkstate.link_state_q` is 001 after
  U15 through U20 and 000 otherwise. Both
  `u_usbdev.cdc_usb_to_sys.u_sync_{1,2}.q_o[13:11]` are checked on every
  system edge. The two USB phases put U15 two units before or after S8,
  moving the first changed capture from after U15 to after U16.

## Reading the labels

`roots` lists main, IO, IO/2, IO/4 and USB enables. `reset_n` lists USB
then system. Passed edges include edges during reset. `late` counts active
system intervals containing a source change. `changed` counts intervals
whose sampled words differ. Both need a previous active sample in the
window. A count of zero can mean there was no sampling opportunity.

* `wait_main` withholds main power good. `wait_valid` runs raw USB but
  withholds USB valid. Both block IP clocks. `no_usb_edges` advertises
  USB valid without edges, leaving four roots enabled and status low.
* `wait_otp` and `wait_lc` pass 24 USB and 12 system edges under reset.
  `wait_rom` reaches FastPwrStateRomCheck, which drops the reset requests
  before ROM completion (`hw/ip/pwrmgr/rtl/pwrmgr_fsm.sv`, lines 265–274).
  Both changes reach the receiver while fetch stays Off.
* `stop_usb` and `stop_io` remove a raw clock after boot. Status stays high
  throughout the window. The clock manager feeds back synchronized
  enables (`clkmgr.sv`, lines 330–384). It never counts incoming edges.
  `pause_io` removes IO for four system periods
  starting at offset 2,600. USB goes 000 to 001 to 000 between active
  system samples. The checker records one late interval and zero changed
  samples. These three profiles and `no_usb_edges` deliberately keep the
  validity response high during clock loss.

## Remaining assumptions

The testbench supplies power good and validity from the AST requests on
falling AON edges. It returns OTP and LC done after their requests and
ROM done/good after system reset release, on falling fast-clock edges,
except for the named stalls. OTP, LC and flash report idle. Four TL-UL
request inputs, sleep, external reset and wake requests are zero.
Escalation is idle, scan and clock bypass are Off, and DIO pins 8, 9,
10 and 12 are set to 1, 1, 0 and 1. Operating checks include no writes to
USB, clock or power CSRs, no link reset, SOF or USB B-port request, no
strap pulse and no low power during the released observation. Cold boot
itself includes low power and a strap pulse.

These boundary inputs replace the rest of the SoC. Their joint
reachability, analog validity during clock loss, the full constraint set,
coincident edges, metastability and all initial states remain outside
this simulation. See the [reconnect proof](../hold_usb_review/README.md)
for arbitrary binary history given passed ticks. All rows concern one
posted status path and must not be counted as independent defects.
