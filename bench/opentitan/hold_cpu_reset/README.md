# Earlgrey CPU dump capture across reset and clock changes

The four CPU sources in the [lane map](../hold_crash_idle/lanes.csv)
share the reset manager's capture enable. This experiment asks when an
open MAIN gate excludes a dump. It also checks one data lane group
through a real capture. Excluding capture cannot establish data-hold on
a successful transfer.

## Reproduce

Use the [pinned checkout and generated primitives](../README.md) at
`ed044fc9760bdf9fc075d0015ba1db07fa075355`, Python 3.10+, Yosys with
the Slang plugin and `yosys-abc`. Run from the repository root.

```sh
python3 -B bench/opentitan/hold_cpu_reset/check.py --output build/cpu-reset
```

[extract.py](extract.py) checks [the source hashes](sources.sha256) and
builds the local model from the power FSM, clock status filter, reset
controllers, CPU_INFO_CTRL.EN logic, dump slots and next-address RTL.
The output directory contains the extracted files, ABC proof log and
nine Yosys SAT witnesses with VCD, JSON and per-sample CSV. The checker
recomputes the two synchronizers, capture, PC increment and stored slot
at every step. The fixed [labels](expected.csv) describe pre-edge step
values. `stored_after` is read at the following step.

## Conditional proof

One step ends at a rising IO_DIV4 power-up clock edge. The tick count
is the number of raw MAIN rising edges since the previous IO_DIV4 edge,
saturated at three. The two synchronization stages see a constant IP
request and system reset source within that interval. In the model
MAIN and IO_DIV4 do not have simultaneous edges.

ABC PDR checks all reachable steps after the modeled reset. At a sample
where CPU reset is released, low power is inactive and the second NDM
stage is zero, both the dump event and the capture input must be zero
if either of the following conditions holds.

* The power manager still requests IP clocks.
* The MAIN enable synchronizer is high and the last three intervals,
  including the current one, contain at least two raw MAIN rising edges
  in total.

The hardware-reset cause with CPU up implies three consecutive samples
with the IP request low. Two MAIN edges then suffice to flush that
request through the gate synchronizer. The proof also checks the
low-power cause and the relationship between the event and the armed
capture. It leaves the CPU information register writable.

## Controls and scope

At step 46, `late` has only one MAIN edge in the last three intervals.
The gate is still open. Counting four intervals would include three more
edges and give an incorrect exclusion. An eligible fetch changes the
PC from 252 to 256, and the slot stores 256. `stall` stores 252 with
the same clock history. `locked` prevents arming and leaves the slot at
zero. `two` and `split` both close the MAIN gate by the sample. The
other controls cover a quiet sample, an NDM request, a reset with CPU
down and low-power entry.

The [wrapper](cpu.sv) releases power, clock-filter and local-controller
resets independently once. The receiver slots leave reset after one
step. Scan is off. Other clock-root enables, firmware writes, power
handshakes and completion inputs are free in the proof. The SAT examples
drive these inputs explicitly. They exercise slot 2 with an uncompressed
fetch, no redirect and at most one eligible PC advance per interval.
The other three data slots are outside this data experiment.

A static MAIN gate value alone supplies no edge-history guarantee.
The [NDM input assumptions](../hold_dm_idle/README.md) also need separate
evidence. The [cold control proof](../hold_cpu_controls/README.md)
derives no capture under explicit startup conditions. It exercises no data
transfer. These labels apply to the local digital model. A whole-chip
trace, timing violation or unconditional waiver cannot be inferred.
