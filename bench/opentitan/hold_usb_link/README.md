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

## Local capture windows

The [capture labels](capture.csv) ask a separate temporal question for
the three link bits. After the first passed system tick, a later one is
`late_capture` if the link state changed since the last such tick,
including a simultaneous USB transition. The monitor remembers a
change even if the source returns to its old value. `changed_capture`
checks whether the value entering stage 1 differs from its previous
sample. With coincident edges both FFs sample pre-edge values.

Each run starts at the checked zero loads with no further reset. The
system and USB clocks can stutter independently. The ingress conditions
above hold. These are local clock events. Clock-gate scheduling, clock
ratios, analog effects and reachability from a whole-chip boot are
outside this test. The observed transition changes a single bit. It
demonstrates a digital hold-window violation in this cut and gives no
evidence of multibit tearing, metastability or a chip defect.

* With both ticks and VBUS arbitrary, SAT excludes a late capture in
  steps 1 through 8 and a changed sample in steps 1 through 9.
* In the two pulse cases USB ticks at steps 1 through 10, the system at
  9, 11 and 12. Step 13 observes the last update. VBUS is low except at
  steps 2 through 6 or 2 through 7. Five high samples leave both stages
  and the source zero through step 13. Six force a late, changed capture
  at step 11. The source becomes 001 on step 10. The new sample reaches
  stage 2 on step 12.
* With VBUS high and continuous USB ticks, system ticks 1 and 9 show
  a late capture at step 9. Stage 1 still samples 000 on that edge.

The runner writes WaveJSON and VCD witnesses as `five_high`, `capture`
and `coincident`. Before writing labels it checks every pre-edge sample
of VBUS, write enable, link reset, both ticks, link state, both status
stages and both capture flags. This distinguishes pulse widths with
the same sequence of transitions.
The Yosys VCD places step 1 at timestamp 0, followed by
timestamps 2, 3 and so on. A register update first appears at the
next pre-edge observation.

## Link state transitions

[Transition labels](edges.csv) enumerate all eight pre-edge link codes
and their joint next values from the actual three D cones. The free
projection allows every other FF to vary at each step. The J projection
additionally requires the two reset detector FFs to be zero, as proven
by the ingress induction. VBUS can change in both projections.

| Scope | SAT pairs | Pairs from the reset component | Two or more bits change in that component |
| --- | ---: | ---: | ---: |
| Free | 24 | 22 | 9 |
| J detector | 20 | 8 | 2 |

`min_edges_to_q` counts steps from disconnected (000) to the source
in this graph. A missing route rules out the transition from reset in
the given scope. A route is a lower bound on the number of USB edges.
The projection drops the VBUS filter and inactivity timer histories.
For example, it permits 000 to 001 in one edge although the timed
model requires at least nine. Under J only 000, 001 and 010 appear
in the reset component. Both directions between 001 and 010 change
two bits. No simultaneous bit-arrival assumption enters this count.

## Mixed samples at the two-stage output

[Mixed-sample labels](samples.csv) cover one coincident source and
destination edge followed by two destination edges with stable data.
The [miter](samples.sv) lets each lane of the first stage take its old
or new value independently. The second stage reads the previous first
stage. The status inventory verifies the two Q-to-D aliases and field
mapping against the RTL before this experiment.

Yosys enumerates the joint old, new and second-stage words after two
destination edges. The runner checks all 80 free and 64 J tuples against
the per-bit choices, including starts outside the reset component. The
CSV retains only starts in the projected reset component.

| Scope | Distinct tuples | Output differs from both endpoints |
| --- | ---: | ---: |
| Free | 68 | 30 |
| J detector | 17 | 4 |

The four J cases are 001 to 010 or the reverse, each sampled as 000
or 011. The first code reports disconnected. The second reports active,
which cannot be a sender state in the projected J reset component.
No single-bit change admits a third word. In all cases the second
stage reports the new code after the third destination edge.

The WaveJSON and VCD traces start with both stages at 001. For a
001 to 010 transition, `mixed_zero` and `mixed_active` show the two
mixed samples and `intact` shows a clean 010 sample. Step 2 observes
the first stage, step 3 the second and step 4 recovery. This experiment
models a local coincidence with freely chosen lane delays. Counts do
not measure probabilities, analog behavior or full-chip reachability.

## Continuous VBUS from reset

[Powered link edges](powered.csv) cover the [timing model](timing.sv)
from simultaneous USB and system reset through an indefinitely long
powered interval. Require J at the pins, no register writes, VBUS high,
no subsequent reset and an inactive transmitter at the RX input.
The last condition is additional. The ingress proofs fix the reset
detector, pin swap and receiver mode. A separate induction keeps the
power override disabled. One step advances one USB edge.

The timing cut retains both input stages, the VBUS filter, line state,
sampling phase, symbol history, tick divider, inactivity FSM and timer.
Yosys verifies the first 20 edges from the actual loads. All retained
bits start at zero except the 12-bit symbol history at 0xaaa. By the
20th edge the receiver sees three J symbols and inactivity counting
is enabled with timer zero and divider 20.

The divider visits 0 through 48 inclusive. The timer tests 3,000 before
incrementing. While counting, SAT verifies one step of both counters,
continued J detection and the link update for every remaining FF input.
Thus `49 * timer + divider` advances by one up to 147,048. USB edge
147,049 enters powered suspend (001 to 010). SAT separately proves
that this state persists and emits a local expiry witness in
`expiry.json`. This proves one two-bit transition from reset. A reverse
transition is absent. The mixed words 000 and 011 still require the
coincidence and lane delay model above.

## Disconnect and reconnect

[VBUS labels](vbus.csv) leave the power sense input free on every USB
edge and retain the other continuous-power assumptions, including TX
inactive. The reduced model admits exactly seven link transitions.
The only two-bit change is 001 to 010. Its two possible mixed outputs
remain 000 and 011 under the sample model. The reverse change in the
shorter J projection cannot occur under these conditions.

The first 20 edges admit only states 000 and 001. By then the receive
history holds three J symbols independently of VBUS. Induction keeps
that history and bounds the state to 000, 001 or 010. It rules out
both 000 to 010 and 010 to 001. Each remaining pair occurs either in
the continuous-power proof or in an explicit VBUS trace.

The runner checks every pre-edge VBUS and link sample in three
WaveJSON traces with matching VCD files.

* `powered_drop` starts at reset, with VBUS high for nine edges before
  it goes low. The state returns from powered to disconnected on edge 18.
* `short_drop` starts in the powered suspend invariant. Five low
  samples followed by eleven high samples leave the link suspended.
* `reconnect` starts in the same invariant. Six low samples followed
  by ten high samples force disconnection on edge 9 and reconnection
  on edge 15. This passes through 000 instead of jumping from 010 to 001.

The two suspend schedules start locally. The continuous-power proof
establishes this starting condition from reset. Timing through a board,
clock ratios and activity outside the idle TX assumption remain open.

## Replay

Prepare the [pinned Earlgrey filelist](../README.md) at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Put Yosys with Slang on PATH
and run from the repository root.

```bash
python3 -B bench/opentitan/hold_usb_link/usb_link.py --output build/usb-link
python3 -B -m unittest discover -s bench/opentitan/hold_usb_link
```

Run `yosys -s edges_free.ys` and `yosys -s edges_j.ys` in the output
directory to replay the projections. Run `yosys -s samples.ys` for the
witnesses and `yosys -s samples_free.ys`, `yosys -s samples_j.ys`
for the sample sets.

Run `yosys -s powered.ys` and `yosys -s vbus.ys` to check the timing
induction and the three drop schedules.

The output includes `usb_link.csv`, the prerequisite proofs under
`ingress/`, the extracted circuit, and thirteen local SAT proofs. Replay
`yosys -s prove.ys` in the output directory. The `power` and `disconnect`
WaveJSON traces start from the checked reset values. The `write`,
`clear` and `link_reset` controls exercise individual interfaces at one
edge. A software write can program the address, a hardware clear can
change an already programmed address, and an incoming reset event can
make the first synchronizer stage high.

## Optional depth regression

After running `usb_link.py`, use its existing output directory to replay
the [timing cone](timing.sv) with the [two receiving stages](depth.sv).

```sh
python3 -B bench/opentitan/hold_usb_link/depth.py --output build/usb-link
```

The powered-link induction supplies stable history through USB edge
147,000 or 147,048. Both stages initially hold 001. The model passes
one system edge with each USB edge. Every first-stage bit can select the
old or new source value independently. At USB edge 147,049 the source
changes from 001 to 010. The second stage can show 000 or 011 two
observations later. [Expected results](depth.csv) exclude mixing through
step 50 or 2 and require a witness at step 51 or 3. Both VCDs accompany
the generated CSV. With coherent sampling the 51-step check excludes
mixing. A bounded pass covers only that prefix. Actual clock alignment,
analog timing and downstream use remain outside this local experiment.

### Offset 2:1 sampling

The last two rows of [depth.csv](depth.csv) share a trace. The nominal
USB and system frequencies are 48 and 24 MHz. This schedule places each
system edge strictly between USB edges. A step with `sys_before_usb=1`
first samples the previous USB value and then advances USB. System
samples occur on steps 1, 3 and 5. This ordering works because the
extracted sender has no feedback from the two receiving stages.

Keep the continuous-power premises above. Start after USB edge 147,047
with `counting=1`, `timer_q=3000` and `ns_q=47`. Both receiving FFs start
with arbitrary values. The sender changes from 001 to 010 on step 2.
Yosys proves the two outcomes separately.

* On step 3, the first stage samples 010 after sampling 001. The sender
  changed during the local data-hold window.
* On step 5, the second stage copies 010. The new value is visible in
  the pre-edge observation at step 6.

The same depth command writes `offset.ys`, `offset.json` and `offset.vcd`.
The digital data-hold violation can coexist with a clean 2-stage transfer.
The schedule assumes passed local clocks. It does not establish gate
availability, analog effects, or a failure in the receiving logic.
