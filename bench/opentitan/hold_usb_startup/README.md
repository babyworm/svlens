# Earlgrey USB startup data-hold windows

Six consecutive high VBUS samples force a change at the first system
capture following USB edge 9. Five highs followed by one low leave the
sample unchanged at that capture. [The four labels](expected.csv) cover
two noncoincident 2:1 schedules and both pulse lengths.

| Repeating order | USB edges at capture | Capture step | VBUS 111110 | VBUS 111111 |
| --- | ---: | ---: | --- | --- |
| USU | 9 | 15 | unchanged | changed |
| UUS | 10 | 16 | unchanged | changed |

Step 1 applies both asynchronous resets. Both stay inactive from step 2.
U and S denote passed USB and system clock edges. Only the first six USB
samples of VBUS are fixed. Later VBUS values, bus reset events, activity
and SOF are free. Both schedules use a known previous system sample of 000.
The software power-sense override is disabled.

Two input stages and a six-sample filter precede the FSM. In the positive
case the source moves from 000 to 001 on USB edge 9. The second schedule
allows one more USB update before capture. The code can then differ from
001. Both schedules check two properties at the specified capture.

* `late_capture` records any source change since the preceding system
  sample, including a change that has since reversed.
* `changed_capture` compares the incoming link word with the preceding
  first-stage sample.

These bounded labels describe the cut at the local clocks. They do not
establish system-level clock availability, reset reachability, analog
timing, mixed-bit reception, a consumer failure or a chip defect. The
five-high control makes no claim about later captures.

## Replay

Run from the repository root with Yosys on PATH. The local checks use
standard SystemVerilog support in Yosys. No OpenTitan checkout is needed
for this part.

```sh
python3 -B bench/opentitan/hold_usb_startup/startup.py --output build/usb-startup
python3 -B -m unittest discover -s bench/opentitan/hold_usb_startup
```

[The checker](startup.py) proves the code after USB edge 9 and the two
capture properties independently for each row. A separate SAT query
writes a VCD through the observation following the receiving edge. A
Python replay checks all clock events, both resets, both input stages,
the filter, the source, both receiver stages and capture flags at every
sample. Yosys places the first sample at time 0 and later samples at their
step numbers. Scripts and logs accompany the four VCDs. For example, run
`yosys -s late_6.ys` from the output directory to repeat the last query
and its two proofs.

## Original RTL evidence

[The reduction](usb_startup.sv) adapts lowRISC OpenTitan, Apache-2.0,
revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Paths below are
relative to that checkout.

* `hw/ip/usbdev/rtl/usbdev_iomux.sv:106-120,232-240` selects VBUS and
  synchronizes lane 0.
* `hw/ip/prim/rtl/prim_filter.sv:21-48` updates the power level from the
  new six-bit sample history.
* `hw/ip/usbdev/rtl/usbdev_linkstate.sv:34-41,103-110,116-192` defines
  the link state. The reduction cuts the event detectors at their outputs.
* `hw/ip/usbdev/rtl/usbdev.sv:579-587` samples the link word in lanes
  13:11 of a 14-bit status synchronizer. The other lanes carry the frame
  number and are omitted.

To check the original D inputs, follow the [USB link extraction
instructions](../hold_usb_link/README.md) for the pinned checkout and
Yosys with Slang. Reuse an existing extraction by omitting the first command.

```sh
python3 -B bench/opentitan/hold_usb_link/usb_link.py --output build/usb-link
python3 -B bench/opentitan/hold_usb_startup/startup.py --output build/usb-startup --extracted build/usb-link
```

The extra check compares the extracted status lanes with the pinned
[receiver mapping](../hold_usb_link/status.csv). [The miter](extracted.sv)
proves the VBUS input, history and power updates against the extracted
D pins. It also checks the exact update from disconnected and the set
of allowed next codes from powered. Other register values and controls
remain unconstrained. This covers the startup interval. Full FSM
equivalence is outside the scope of this check.

## Compare the tool

```sh
python3 -B bench/opentitan/hold_usb_startup/startup.py --output build/usb-startup --svlens build/svlens
```

The optional run writes `svlens.csv`, one JSON report per mode and any
tool-generated data-hold VCDs. Each mode must identify the two-stage
Ac_cdc04 crossing from `usb_startup.link_state_q` to `usb_startup.stage1`.
The tool receives neither pulse length nor the prescribed edge order.
Its free-clock witness and periodic recheck have different scope from
the four labels. Compare coverage separately from the bounded property.

The following observations were reproduced with svlens 0.5.4 and Yosys
0.72+34. They describe tool behavior, independent of the expected CSV.

| Mode | Data-hold | Periodic recheck | Witness steps |
| --- | --- | --- | ---: |
| default | violated | not_requested | 10 |
| periodic | violated | unsupported | 10 |
| fixed_open | not_checked | not_checked | 0 |
| direct | not_checked | not_checked | 0 |
| fixed_probe | violated | violated | 10 |
| direct_probe | violated | violated | 10 |
| vbus_low | proven | not_checked | 0 |

The first two modes use [clock declarations](clocks.sgdc) and synthetic
latch gates with free enables. The witness uses nine USB edges followed
by one system edge. The periodic recheck could not establish an applicable
clock schedule. [Fixed open](open.sgdc) ties both enables high. DIRECT
removes the gates. Both still permit the oracle schedules. All modes
except default request a periodic recheck. `not_checked` means the
corresponding JSON object was absent. It supplies no proof of stability.

The two probe modes add `--data-hold-direct usb_startup.stage1` to
`fixed_open` and `direct`. The structural `Ac_cdc04` CAUTION stays in
place. The free-clock trace has no preceding system sample. Its nine
consecutive USB edges cannot occur at the declared 2:1 periods.
Both periodic rechecks generate a second VCD with the order
`USUUSUUSUUSUUS` and six initial high VBUS samples. The USB update at
step 13 and system capture at step 14 correspond to steps 14 and 15
of `early_6.vcd`, which includes the reset step. The CSV column
`periodic_usb_sys` uses U for USB and S for system. An empty column
means the tool supplied no periodic witness. This single trace does
not cover the other three bounded labels.

`vbus_low` uses DIRECT with the same diagnostic and fixes VBUS low
throughout operation. The comparison checks the source invariant
independently by Yosys temporal induction with arbitrary ticks
(`vbus_low/low.ys` and `low.log`). This is a stronger constraint than
the five-high control. The latter only rules out a change through the
specified capture. Neither scope establishes a chip-level verdict.
