# Earlgrey USB startup through functional clock gates

With the two clocks running at their nominal ratio and the gates already
open, the fourth active system edge samples the link word after **ten USB
updates**. The previous sample sees zero. The fourth sample changes exactly
when VBUS is high at USB samples 1–6 or 2–7. This is a bounded digital
observation at the first receiver stage. It does not establish a mixed
word, a timing failure, whole-chip boot reachability or a silicon defect.

## Reproduce

Follow the [OpenTitan setup](../README.md) for
`ed044fc9760bdf9fc075d0015ba1db07fa075355`, including generation of the
generic primitives. Run from the repository root with Python 3, Yosys
and Icarus Verilog on PATH. No full-chip elaboration is needed.

```sh
python3 -B bench/opentitan/hold_gate_replay/check.py --output build/gate-replay
```

Omit `--output` for a temporary run. A fresh output directory keeps
`observed.csv`, the Yosys script and log, and one log and VCD per row
at phase 5. Inspect `src_reset_n`, `usb_reset_n`, `sys_reset_n`, both
device clocks, `vbus`, `link`, `first` and `second`. Icarus 14 warns that
it ignores `unique` checks in the original FSM. The replay checks the
state values on every active edge.

## Why the schedule differs

The [earlier startup test](../hold_usb_startup/README.md) supplies passed
edges directly. Here [the clock and reset cut](gates.sv) uses the pinned
dividers, two-stage enable synchronizers, latch gates, register primitives
and two chained `rstmgr_ctrl` instances. Scan and divider step-down are
off. Clocks use scaled periods 8 for IO, 16 for USB and 32 for IO/4,
corresponding to 96, 48 and 24 MHz. The input phase is the offset from
the system source reset release to the next raw USB rising edge.

1. The source reset releases on an ungated IO/4 rise. Both leaf resets
   have been low. They release through two FFs each on the ungated
   power-up clocks. USB software reset control must allow release.
2. With settled gates, the first active USB edge is at phase + 32.
   The first active system edge is at 96. For offsets strictly between
   0 and 16, four USB updates precede the first system sample.
3. System sample `n` follows USB update `2*n + 2`. Samples 3 and 4
   therefore see the states after USB updates 8 and 10. The initial
   order in this cut is `UUUUSUUSUUSUUS`. No coincident edge is scored.

[Yosys SAT](link.sv) checks the original input synchronizer, filter and
link FSM from reset for all binary input histories. The link word is zero
after eight USB edges. At nine it equals 001 if the first six samples
are high and zero otherwise. At ten, SAT proves the nonzero predicate
above. The exact nonzero code may depend on other inputs. This proof is
at the local USB clock. [Icarus](replay.sv) separately checks the timing
and capture through a 14-bit status synchronizer at 15 discrete phase
offsets, comparing each step to the earlier startup reduction.

## How to read the controls

[The labels](expected.csv) use a fixed window of 23 raw USB and 11 IO/4
rises after source release. `passed` counts gated edges including reset.
`active` counts only those outside reset. The VBUS pulse starts after the
first two raw USB edges plus `delay`, regardless of gate state.
`rise_u` is the first active USB update with a nonzero link, or zero if
absent. `changed_s4` compares incoming data with the previous sample.

* Six high samples starting on USB edge 1 or 2 change sample 4. Starting
  on edge 3 delays the change to sample 5. Five highs followed by low
  and continuous low are controls for this window.
* A closed USB gate and a held USB reset both prevent source updates.
  Only the latter still passes USB clock edges. A closed system gate
  permits 21 active USB updates but no receiver sample. The score is
  `NA` whenever the receiver does not sample.
* The running cases use reset defaults and no writes. The gate and reset
  controls inject individual writes at decoded register inputs. The
  shared-root control holds the enable request low despite release.
  These test local dependencies. The power manager normally waits for
  root clock status before releasing resets. Neither the writes nor this
  forced request sequence are claimed reachable during a real boot.

The replay starts at the AON power-on reset output and registered power
manager requests. It assumes no debug reset, no USB input override, J at
the device pins, and no SOF or timer tick in this short interval. Frame
bits are tied low. A reset declaration or a single main-gate level alone
does not establish the required clock history.

## Pinned RTL anchors

[The manifest](sources.sha256) pins the local inputs and integration
references. Paths below are relative to the checkout under `hw`.

* `top_earlgrey/data/autogen/top_earlgrey.gen.hjson` lines 43–81 and
  `top_earlgrey/rtl/autogen/top_earlgrey.sv` lines 1570–1575 and 1747–1809
  give the rates and clock and reset connections.
* In `top_earlgrey/ip/clkmgr/rtl/autogen`, `clkmgr.sv` lines 111–142,
  279–325, 406–433 and 493–520 define the two levels of gating.
  `clkmgr_reg_top.sv` lines 229–252, 307–330 and 580–590 show both
  peripheral enables reset high and share one write strobe.
* `top_earlgrey/ip/rstmgr/rtl/autogen/rstmgr.sv` lines 95–96, 156–201,
  247–339, 434–451 and 569–586 define the reset chain and USB control.
  `ip/pwrmgr/rtl/pwrmgr_fsm.sv` lines 214–270 give the request order.
* In `ip/usbdev/rtl`, `usbdev_iomux.sv` lines 106–120 and 232–240 feed
  `usbdev_usbif.sv` lines 357–364 and `usbdev_linkstate.sv`.
  `usbdev.sv` lines 579–587 map link bits to status lanes 13–11.
