# CPU dump at the edge that asserts SYS reset

With scan Off and low power inactive, the raw dump event forces the
system reset source low **after** that IO/4 edge, given valid power
controller history. The same edge can still store CPU data. The dump
slots use the external reset pin. SYS resets the CPU and leaves those
slots intact.

The [four CPU source groups](../../hold_crash_idle/lanes.csv) share this
control. Only slot 2 has an actual data experiment here. Neither a safe
data-hold transfer nor a full-chip violation follows from these labels.

## Reproduce

Prepare the [pinned RTL](../../README.md#manual-steps) at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Use Python 3.10+, Yosys
with Slang, and yosys-abc. Run from the repository root.

```sh
b=bench/opentitan/hold_cpu_window/terminal
python3 -B "$b/terminal.py" --output build/cpu-terminal
CPU_TERMINAL_RTL=1 python3 -B -m unittest discover -s "$b" -v
```

The runner reuses the [hash-checked extraction](../../hold_cpu_reset/extract.py).
The [14 expected results](expected.csv) comprise one ABC PDR proof,
five UNSAT queries and eight SAT controls. The output includes proof
logs, scripts and VCDs. Only a matching run emits `results.csv`.

## Scope of the proof

[The control cut](control.sv) leaves power responses, clock status and
requests free. One IO/4 edge updates both controllers. The first two
SAT queries establish an invariant over nine power FF bits, by checking
the fast power reset and one arbitrary transition. Hardware reset cause
requires SYS request bit 1. Low-power cause requires the low flag.
The intermediate-state clauses preserve the latter implication.

The next three queries check distinct parts of the consequence.

1. With this invariant and low power inactive, the raw event requests
   SYS reset, including when synchronized NDM triggers it.
2. With scan Off, the request drives `rst_sys_src_n[1]` low at the edge.
3. With scan Off, that source asynchronously clears `rst_sys_n[1]`
   after settling, independently of the MAIN synchronizer's history.

This needs a prior fast power reset or another proof of the invariant.
In `stale`, arbitrary startup admits Active with hardware reset cause and
no SYS request. A register write at step 2 enables capture at 3, yet SYS
stays high. In `scan`, scan reset bypasses the controller. Both are
controls at the cut, with no payload assertion or measured slot value.
Neither is a boot trace.

## Reading the traces

[The receiver monitor](monitor.svh) uses the [reset model](../../hold_cpu_reset/README.md)
with independent one-time releases, noncoincident edges and a modeled
MAIN tick count. PDR checks the post-edge SYS source, the enable equation
and that an enabled slot 2 stores the sampled word when its own reset
remains inactive. The external reset releases after the first step.

`step` selects the pre-edge values of `low`, raw `dump` and the slot
enable `capture = dump && armed`. The three `_after` columns use the
next observation. The source and CPU reset were both high before each
selected edge. Low on either reset signal means asserted.

* `ndm` at 35 and `late` at 46 both store 256 while SYS falls.
  The incoming next PC changed from 252. `stall` stores 252.
* `locked` has a raw event but a disabled slot. `quiet` has no event.
* `power` admits low power. The slot stores 252 and SYS remains high.

A window requiring SYS high through post-edge settling excludes these
terminal reset events. A check ending at capture still sees the slot
update. Do not use a source reset to discard that receiving edge.
