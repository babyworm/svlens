# USB reconnect after an arbitrary history

Six low VBUS samples followed by six high samples force a link change
from 000 to 001 on **passed USB edge 15**, even when the input pipeline,
filter, link word and both receiver stages start at arbitrary binary values.
This extends the [startup test](../hold_usb_startup/README.md) to a later
reconnect. A reset edge at the beginning of the observation is unnecessary.

The [power-on replay](../hold_usb_clocks/README.md) checks whether
the clock and reset controllers pass the relevant edges under explicit
boot responses. Its traces and this proof describe the same FF pair.

## Scope

The proof uses OpenTitan Earlgrey at
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. The [extractor](reconnect.py)
checks that `dio_in_i[13]` reaches `u_usbdev.cio_sense_i` through buffers.
It reuses the [USB link extraction](../hold_usb_link/README.md) to check
both clocks, the asynchronous loads, the D inputs and the two direct
copies of `usbdev_impl.u_usbdev_linkstate.link_state_q[2:0]` into
`cdc_usb_to_sys.u_sync_{1,2}.q_o[13:11]` inside `u_usbdev`.

* Both local resets stay inactive. The power-sense override starts off.
  `u_usbdev.u_reg.reg_we=0` keeps it off. SAT checks the override's D pin.
* A tick represents an edge that actually reached the local FFs. Either
  clock may stop or advance independently. Both can tick in the same
  step and both sample pre-edge values. All other controller state at
  the cone boundary is free on each step of the guarantee.
* USB samples 1–6 see 0. Samples 7–12 see 1. All later samples are free.
  The two input FFs and the six-sample filter force the power flag low
  after edges 8–13 and high after 14–19. Thus the link is 000 after
  9–14, 001 after 15 and nonzero after 15–20.

[The miter](reconnect.sv) proves the D-pin equations first. Temporal
induction then checks two properties over arbitrary edge sequences.
Only the monitor registers have fixed initial values.

1. If a system tick has occurred before USB edge 15, the first system
   tick at or after that edge sees `late=1`. This records any change
   since the previous system tick, including a simultaneous change.
   No assumption forces a future system tick.
2. A system tick with 15–20 completed USB updates sees `changed=1` if
   its preceding system tick sampled after 9–14 completed updates.
   This compares the word entering stage one against its previous sample.

These are digital properties under the stated inputs and passed edges.
The experiment cannot establish whole-chip clock availability, boot
reachability, setup or hold time, metastability, or consumer failure.
Keep the whole-chip data-hold verdict separate.

## Boundary cases

[The nine labels](expected.csv) use a low run, a high run, then low
until the end. The `first` and `next` columns identify the last two
receiving ticks by USB edge number. `after` places each tick after that
edge. `with` places the last tick on the named edge. `periodic` samples
after every second USB tick, giving the nominal 2:1 local ratio.

* `same_edge` sees the old word while the source changes.
  `returned` sees 000 again after a complete excursion. Both have
  `late=1` and `changed=0`. Comparing the two samples alone misses both.
* `short_high` has only five highs. No change occurs in that window.
* `short_low` and `early` each have two traces. The only initial
  difference is the first VBUS sampling FF, `first_q`. The input
  synchronizer's second FF and all six history bits start high, power
  is high, the link is 001 and both receiver stages are 000. All free
  cone inputs stay zero. `first_q_for_quiet` gives the initial bit for
  two zero flags. Its complement forces both flags high. These four
  checks show sensitivity to prior history at this cut. They do not
  establish reset reachability of either starting state.

## Replay

[Prepare the pinned checkout and filelist](../README.md). Run from the
repository root with Python 3.10+ and Yosys with Slang on PATH.

```sh
python3 -B bench/opentitan/hold_usb_review/test_reconnect.py
python3 -B bench/opentitan/hold_usb_review/reconnect.py --output build/usb-reconnect
```

Use a new output directory for each run. The first seven cases have
universal SAT checks over all initial pipeline and link values. Each of
the last two has two SAT checks with concrete initial conditions. All
eleven outcomes have VCD and WaveJSON pairs. The replay checks
the event schedule, every tracked Q update and both flags in WaveJSON.
The final sample is a post-edge observation without another tick.
Inspect `rise.vcd`, `same_edge.vcd` and `returned.vcd` together or rerun
`yosys -s proof.ys` and `yosys -s windows.ys` inside the output directory.

Add `--report path/to/cdc_report.html` or a CDC JSON file to compare
svlens after the proofs. The comparison requires a unique matching
transfer and all three direct lanes. It prints the reported rule and
data-hold status without modifying the reference labels.
