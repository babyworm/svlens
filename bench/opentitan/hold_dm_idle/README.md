# Earlgrey DMCONTROL and the reset synchronizer

Run from the repository root after preparing the pinned Earlgrey file list.
The commands require Yosys with the Slang plugin.

```sh
python3 -m unittest bench.opentitan.hold_dm_idle.test_dm_idle
python3 bench/opentitan/hold_dm_idle/dm_idle.py --output /tmp/hold-dm
```

The runner checks the pinned files, elaborates the top and walks buffer
aliases from `u_dm_top.i_dm_csrs.dmcontrol_q[1]` (ndmreset) to
`u_rstmgr_aon.u_sync.u_sync_1.d_i`. It verifies both synchronizer D inputs.
It extracts all 32 DMCONTROL bits and the five response FIFO control bits
that determine request readiness. `expected.csv` records the reset data.
The optional `--net` accepts a trusted flattened Slang JSON from the same
checkout.

## Conditional result

```text
reset -name u_dm_top.i_dm_csrs.rst_ni -value 0 -async
set_case_analysis -name u_dm_top.i_dm_csrs.dmi_req_valid_i -value 0
```

With no requests from reset release, DMCONTROL stays zero, including the
bit sampled by the reset synchronizer. A second induction step allows all
DMI traffic except an accepted write to address 0x10. Both steps leave the
FIFO state, response readiness and resume acknowledgement unconstrained.

## Earlier requests matter

The two seven-step VCDs start at the local DMI interface. The harness
loads the RTL reset data, allows the FIFO to leave reset and accepts a
write of 1 (dmactive) at step 3. The second write is accepted at step 5.
The request-valid input stays low for the last two steps.

* `write3.vcd` shows ndmreset staying high after a write of 3.
* `write2.vcd` shows ndmreset changing from 1 to 0 during idle. Writing 2
  also clears dmactive, so the next edge clears ndmreset.

The latter control exercises a bit pattern accepted by the RTL. It makes
no claim about debugger protocol compliance. These local witnesses do not
establish JTAG reachability, lifecycle authorization or receiver timing.

## Deriving inactivity from the TAP reset

The [request inventory](request.csv) follows the asynchronous FIFO
between JTAG and the DM. The extractor checks the ready and valid aliases
at the DM pins and the clocks, reset nets and asynchronous loads on all
four pointer words. Only the valid control cone is needed. FIFO payloads
are outside this proof.

Hold `u_dm_top.trst_n_muxed` low throughout and assert
`u_dm_top.i_dm_csrs.rst_ni` low before releasing it. The first condition
holds the three Gray write pointer bits at their actual reset value of
zero. The second initializes both synchronization stages and the binary
read pointer to zero. [One induction step](request.ys) proves all nine
reader bits stay zero and `dmi_req_valid_i` stays low for arbitrary ready.
It therefore supplies the no-request premise for DMCONTROL above. A
constant high DM reset during observation alone leaves its initial state
unspecified.

* `stale_read.vcd` omits reader initialization. A prior read pointer of
  one makes valid high immediately despite a zero write pointer.
* `stale_write.vcd` omits the writer reset. A prior Gray pointer of one
  gives valid samples 0, 0, 1 across the two synchronization stages.

These controls describe initial states at the FIFO cut. They leave
earlier system operation and physical reset timing open.

## The crossing only samples bit 1

The [one-edge checker](dm.sv) also proves an exact next-state relation
for arbitrary current DMCONTROL and response FIFO bits. At the local
interface let `write` mean an accepted DMCONTROL write. With reset
inactive the next sampled bit is

```
next_ndmreset = dmactive && (write ? request_data[1] : ndmreset)
```

Given an initial zero on bit 1, keep
`dmactive && write && request_data[1]` false on each edge. This allows
reads, unrelated writes and even writes to DMCONTROL. Tests leave every
other DMCONTROL bit free, including the earlier value of dmactive.

The [three witnesses](lane.csv) use complete DMCONTROL words. For
each accepted write SAT proves the full next word and separately
finds a trace where the word changes.

| Trace | Prior word | Write data | Next word | Effect |
| --- | --- | --- | --- | --- |
| `clear.vcd` | 1 | 0 | 0 | Deactivate, keeping ndmreset low. |
| `activate.vcd` | 0 | 3 | 1 | Activate while ignoring the requested ndmreset. |
| `set.vcd` | 1 | 3 | 3 | Raise ndmreset while active. |

These are digital one-edge results at the DMI boundary. They describe
neither a constant word nor a protocol guarantee during active traffic.

## Reader startup without DM reset

With the writer held at zero, [the reader projection](settling.csv)
counts all 512 initial reader words for each constant ready value. Each
word packs the binary read pointer in bits 2:0, the first sampled Gray
pointer in 5:3 and the second in 8:6. Yosys enumerates 1,024 transitions
of the extracted cone. The checker requires one successor per input and
checks that zero is absorbing for both ready values. Valid samples count
pre-edge highs. A value of -1 marks a nonzero cycle.

* Reader reset gives the all-zero word immediately. Readiness can vary.
* Without reader reset the synchronizer clears after two reader edges.
  Seven further edges with ready high suffice to reach zero. The
  [bounded proof](settling.ys) leaves ready free on the first two edges.
  With ready always high, 64 starts require all nine edges.
* With ready always low, 448 starts never reach zero. A nonzero binary
  pointer can hold valid high forever even after both stages clear.

The same stale first stage (word 8) yields eight valid samples before
settling in `drain.vcd` and one transient valid sample with no transfer
in `stall.vcd`. These starts need not be reachable during chip boot.
Draining the reader does not undo previous DMCONTROL updates. The
no-request proof above still requires reader initialization.

## DM pulse at the two receiver stages

The extractor checks the actual clock and asynchronous reset on both
receiver FFs (`u_rstmgr_aon.clk_i` and `u_rstmgr_aon.local_rst_n`).
SAT proves the first D samples exactly DMCONTROL bit 1, the second D
samples the prior first stage and the reset manager observes stage two.
Every other bit is free in this check. Both FFs reset to zero.

[Six schedules](capture.csv) use the same local writes as `write2.vcd`.
Step 1 loads both reset values. Each step advances the DM once. The
receiver ticks on steps 3 through 8, optionally skipping step 6. Samples
in the CSV precede the step. The source rises at step 5 and falls at
step 6. When an edge coincides, `take_new=1` selects the post-edge level.
The receiver always uses the previous first stage at its second D input.

| First-stage choice at rise | Choice at fall | Stage two at steps 7 and 8 | VCD |
| --- | --- | --- | --- |
| Old | Old | 01 | `pulse.vcd` |
| Old | New | 00 | `lost.vcd` |
| New | Old | 11 | `double.vcd` |
| New | New | 10 | `advanced.vcd` |
| Old | No tick | 00 | `miss.vcd` |
| New | No tick | 01 | `early.vcd` |

Separate SAT checks prove each of the two output samples per schedule.
Each VCD also shows DMCONTROL changing from 0 to 1 with both stages
remaining low. Sampling choices are digital overapproximations. The
checks leave physical clock alignment, pulse widths, system reset
feedback and reachability from external traffic open.

## First request after both pointer resets

[Latency schedules](latency.csv) use all 27 pointer FFs, including the
return synchronizer and registered read pointer on the write side.
The extractor checks their clock, active-low reset and zero reset load
and retains the actual D, ready and valid cones. A step advances either
clock, both or neither. The tables show pre-step samples. On coincident
edges, the first read-side stage can sample either the old or new
write pointer. Return samples use the pre-edge read pointer.

The [one-transfer model](fifo.sv) starts with both sides reset, then
leaves resets inactive. Offers stop at the first accepted write.
Yosys proves by temporal induction that valid appears after exactly
two reader edges starting with the first sampling the updated pointer.
A coincident receiver edge can count as the first or can miss the
update. Thus the second or third reader edge counting that coincident
edge asserts valid. Consumption then needs a further reader edge with
ready high. There is no bound on elapsed time if either clock stalls.

Each case produces a VCD. `new` and `old` attain the two bounds,
`pause` and `wait` distinguish missing clock edges from backpressure,
and `no_launch` and `no_reader` are negative controls. These checks
use a free offer at the FIFO boundary and make no claim about transfer
data or simultaneous operation elsewhere on the chip.

## Reset ordering and stale valid samples

[Eight reset histories](epochs.csv) start with a launch on step 1.
The harness uses active-high assertion indicators `wr_rst` and `rd_rst`
for the active-low RTL resets. Assertion loads zero at the step boundary
even when a clock is stopped. An opposite-side tick on that step
observes the pre-reset pointer. Release timing is a digital assumption.

[Six SAT checks](dm_idle.py) establish the following from arbitrary
pointer values. An empty state here requires zero binary and Gray write
pointers, all reader registers zero, and valid low. The return pipeline
need not be zero. These conditions guarantee no stale valid after the
last assertion under any of these histories.

* Overlap the resets for one step.
* Reset the writer first and admit no write until the reader resets.
  Zero write pointers persist in the gap.
* Reset the reader first and inhibit reader ticks through the write
  reset assertion. This keeps its two pointer samples at zero.

Afterward the empty state is inductive while no write is accepted,
including across clock stalls. This property gives no guarantee about
activity before the final assertion. The `ordered`, `guarded` and
`overlap` controls exercise these histories. In `fresh` the writer
accepts a new transfer while the reader remains in reset. Valid at step
7 belongs to that new transfer.

In `stale` the reader resets at step 2, samples the previous write
pointer at step 3, then the writer resets at step 4. The second stage
presents this old sample after step 5. Valid pulses at step 6 despite
no new launch. In `accepted` readiness at step 6 advances the read
pointer, so valid remains high through step 8. In `reader_only` and
`writer_only` the first request was already consumed. Resetting only
one pointer domain can reassert valid at step 8. These are local FIFO
control counterexamples. Whole-chip reset coordination may rule out
their schedules.
