# Earlgrey CPU dump capture window

The four [labels](expected.csv) answer whether the reset manager can
assert `u_rstmgr_aon.u_cpu_info.dump_capture_i` in this local model.
All four CPU dump sources share this control. Closing it makes transfers
unreachable. That result supplies **no successful data-hold test**.

The [terminal-edge experiment](terminal/README.md) checks the slot
after a capture. A dump can reset the CPU on that edge while the
independently reset slot still stores the pre-edge word.

| Profile | MAIN enable after reset | NDM request | First possible capture step |
| --- | --- | --- | --- |
| free | free | free | 14 |
| main_open | 1 | free | 14 |
| quiet_ndm | free | 0 | 18 |
| both | 1 | 0 | unreachable |

Step 1 loads the reset values. Step 2 is the first released IO_DIV4
sample. The labels use the pre-edge capture signal. When NDM is free,
the earliest witness goes through both NDM synchronizer stages and
`ResetNone`. With NDM quiet, a MAIN enable drop permits a power-manager
reset cause. In the last profile an open MAIN enable prevents the
filtered clock status from falling after startup. Both causes of a
subsequent dump are then blocked.

## Exact assumptions

[The wrapper](window.sv) uses one local IO_DIV4 tick per released
step. The power-manager reset, clock-manager reset and reset manager's
`local_rst_n` act together once and stay inactive after release.
They initialize the power FSM, both clock filters, first-reset flag,
two CPU reset samples, two NDM samples and CPU_INFO_CTRL.EN. The first
reset flag loads one and EN loads zero. The receiver slots have their
own reset. The property stops at the capture-enable pin before the slots.

* `keep_main=1` sets the sampled output of the MAIN gate synchronizer
  high on **every** released sample. The model sets this boundary to zero
  during reset. The two upstream MAIN flops are cut at their output.
  The model does not establish when the real gate could first open.
* `quiet_ndm=1` keeps the input of the local NDM synchronizer low
  throughout reset and operation. The two stages also reset to zero.
  See [DM initialization](../hold_dm_idle/README.md) for a separate
  sufficient condition at the producer.
* A zero profile flag leaves the corresponding input free after reset.
  Other gate outputs, reset requests, power responses, CPU-up and CSR
  transactions can vary independently at each edge. The extracted
  address, write, register lock and enable-update logic still applies.

These are local operating assumptions. The experiment does not prove
full-chip boot, software permissions, asynchronous timing, a simultaneous
source-data change, or an Earlgrey CDC defect. It does not discharge the
full-design data-hold checks.

## Reproduce

Prepare the [Earlgrey file list](../README.md) at OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Put Yosys with Slang and
`yosys-abc` on PATH. From the repository root run

```sh
b=bench/opentitan/hold_cpu_window
out=build/cpu-window
python3 -B "$b/window.py" --output "$out"
CPU_WINDOW_CUT="$out/cone.json" python3 -B -m unittest discover -s "$b"
```

The [extractor](extract.py) checks the [pinned sources](sources.sha256),
shared clock, FF widths, reset polarity, reset loads and the two
synchronizer chains. It also checks the [127 CPU data lanes and one
constant](../hold_crash_idle/lanes.csv). It rejects any additional FF
feeding the retained control logic. `--net PATH` reuses a trusted flattened
Yosys JSON from the same checkout. `--cut PATH` replays an existing
`cone.json` with ordinary Yosys and ABC and skips source validation.
Keep generated netlists and waveforms outside the source tree.

[The checker](window.py) uses ABC PDR on the sole output, capture.
For each reachable profile Yosys SAT excludes capture at all earlier
steps and writes a witness at the listed step. For every profile a
second SAT query reaches Active with the clock status high, EN set,
first reset cleared and capture low at step 21. Thus the closed case
still admits an armed controller. The runner checks WaveJSON samples
and saves matching VCDs, proof scripts, logs and `results.csv`.
The four profile directories contain `ready.vcd` and the three reachable
profiles also contain `capture.vcd`.

## Optional CDC observation

```sh
python3 -B "$b/window.py" --cut "$out/cone.json" --output "$out" --svlens build/svlens
```

This adds a synthetic one-bit transmitter and a receiver with the actual
capture enable. No actual CPU payload is replayed. The structural message,
data-hold assessment and any tool VCDs appear in the profile directories.
`svlens.csv` records observations separately from the reachability labels.

With svlens 0.5.4 the three reachable cases produced synthetic data-hold
violations. The closed case was unproven with no reachable capture.
Absent assessments are recorded as `not_checked`. A receiver invariant or
mode mask is recorded by its own name. A generic proof requires separate
scope review. None of these is counted as an observed successful transfer.

## RTL provenance

Paths are relative to the pinned lowRISC OpenTitan checkout, Apache-2.0.

* `hw/top_earlgrey/ip/rstmgr/rtl/autogen/rstmgr.sv:119-129,669-745`
  synchronizes NDM, tests reset causes and combines the dump event with EN.
* `hw/ip/pwrmgr/rtl/pwrmgr_fsm.sv:185-310` advances boot and tests clock
  status before a reset or low-power request can proceed.
* `hw/top_earlgrey/ip/clkmgr/rtl/autogen/clkmgr.sv:328-384` synchronizes
  the AND and OR of the root clock enables and filters both histories.
* [CPU dump lane checks](../hold_crash_idle/README.md) verify the
  downstream slot equation in a separate experiment.
