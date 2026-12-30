# Data-hold and delivery

[staged.sv](staged.sv) sends one bit under a toggle handshake. Both clock
domains use two flip-flops to sample the other domain's toggle. With
`Early=0` the request and payload are published together. With `Early=1`
the request is published one source cycle before the payload.

Run `python3 -B -m unittest test_labels` from this directory to check all
three CSV files using only Python. The test derives the labels from edge
timing, checks every expected case exactly once and checks the recorded
cover status. It does not run the proof engines.

## Capture roles at a MUX

[check_roles.py](capture_roles/check_roles.py) pairs nine two-clock
designs with local-clock controls. `cases()` yields each source expression,
`rtl()` emits the SystemVerilog and `roles()` labels the 48 launch and
capture bit pairs across the two-clock designs. The pin list uses
least-significant bit first. Each element is a direct input number or a
tuple of select, low arm and high arm. In `both` and `reverse` the same
launch bit controls one D pin and supplies data to the other.

Run `python3 -B bench/data_hold/capture_roles/check_roles.py` from the
project root with Yosys and Icarus Verilog. It checks the mapped DFF and
MUX pins and replays all 216 binary input words across the nine designs.
The input sweeps verify the intended digital function. The local-clock
controls, crossing reports and optional VCD steps are tested separately
with `python3 -B tests/test_cdc_payload_hold.py build-release/svlens -k capture_role`.
The capture label concerns the bit pair selected in that trace. Signal
equality with one fixed pair of MUX arms cannot establish the role.

## First capture at a known depth

[direct/late.sv](direct/late.sv) increments a counter from reset for
`Wait` source edges, then changes the word on source edge `Wait+1`.
The earliest first capture is step `Wait+2` under freely scheduled
clocks. [Six cases](direct/expected.csv) cover steps 40 through 92.
[replay.sv](direct/replay.sv) also samples after one fewer source edge
and checks that both stages still read zero.

Run from the repository root with Icarus Verilog and the built checker.

```sh
python3 -B bench/data_hold/direct/check.py
python3 -B tests/test_cdc_payload_hold.py build-release/svlens -k checked_direct_capture_depth
```

The test selects `--data-hold-direct late.stage1` and checks the exact
depth and a budget one step shorter. For the default `Wait=90`, depth
91 leaves data-hold unproven and depth 92 gives a change at step 91 and
a capture at step 92. This is a diagnostic of first-sample timing.
Whether the word requires a stability guarantee depends on its use.

## Directed samples

[samples.csv](samples.csv) labels individual transfers. Clocks run through
a common low reset. A accepts 1 at time zero, the bus input returns to 0
and B stays ready. The first positive B edge after release is at
`phase_b_ps`. Edges never coincide. Both periods and all times are in ps.

* `data_hold` is violated if the payload changes between the previous B
  edge and the B edge that consumes it.
* `delivery` compares the accepted bit with the registered result of that
  consumption. The checker observes the enable even when Q stays constant.

For a 10 ns A clock and a 4 ns B clock, the early request with a 1 ns
offset consumes the old 0 at 9 ns. B acknowledges it before the payload
arrives at 10 ns. A 3 ns offset consumes the correct 1 at 11 ns, yet the
payload changed after the B edge at 7 ns. These are digital observations.
They do not model physical setup, hold time or metastability.

Run the edge checks from this directory with Verilator 5 and Python 3.

```sh
python3 -B -m unittest test_replay -v
```

To inspect both variants on one waveform, run the following commands.
The offer is at 100001 ps in the VCD. The two instances are
`twins[0].dut` and `twins[1].dut`.

```sh
out=$(mktemp -d)
verilator --binary --timing --trace --top replay --timescale 1ps/1ps \
  --Mdir "$out/obj" "$PWD/staged.sv" "$PWD/replay.sv"
(cd "$out" && obj/Vreplay +period_a_ps=10000 +period_b_ps=4000 +phase_b_ps=1000 +waves)
```

## All-phase proof

[formal.csv](formal.csv) lists separate unbounded safety checks for each
clock pair and variant. [monitor.sv](monitor.sv) applies four common reset
steps. It then advances one rising edge per step, starting at an arbitrary
rotation of the joint period. These rotations cover all initial phase
offsets for uninterrupted clocks with distinct edges. Coincident edges
and jitter are excluded. `send` and `d` are unconstrained. `ready` is
unconstrained for `free` and tied to 1 for `high`.

The data-hold check remembers every change since the last B edge, including
pulses that return to the old value. Delivery checks that each consumption
has an outstanding offer, that the offer was never overwritten, and that
B captured the accepted bit. Eventual delivery is outside the proof.
Each check requires a traffic witness after reset. A accepts 1, B consumes
an outstanding offer with that value, and the next step observes 1 in B's
register. A capture without an offer cannot satisfy this cover. The witness
may use any one initial phase. It does not establish traffic at every phase.
The `reached` values in `sweep.csv` require this cover in both runs.

A violation means that at least one trace fails. The two columns may have
different witnesses. At 10/2 ns with `Early=1` and `ready` high, the data-hold
check passes for every phase even though B can consume stale data.

Run with Python 3.9+, SymbiYosys (`sby`), Yosys with
`formalff -declockgate`, `yosys-abc` and Z3 on PATH. ABC PDR checks safety
and SMTBMC checks reachability within 36 steps. Tests skip missing tools.
The standalone script requires all tools and prints the computed labels.

```sh
python3 -B -m unittest test_formal -v
python3 -B formal.py | diff -u formal.csv -
```

To retain proofs and counterexamples, pass an empty directory to `run`.
Failed properties include a `check_prove/engine_0/trace.vcd` file.

```sh
out=$(mktemp -d)
python3 -B -c 'import formal, sys; formal.run(formal.Path(sys.argv[1]))' "$out"
```

## Reproduce the two data-hold results

From this directory, run the early request with the declared 10 ns and 13 ns clocks.

```sh
svlens cdc --top staged -G Early=1 staged.sv --sdc staged.sdc \
  --data-hold-periodic --format json -o out
```

Expect exit code 1. For the data_a to data_b crossing the free-clock
`hold_check.status` is `violated`. Its SDDSD order cannot occur at these
periods and `hold_check.periodic.status` is `proven`. Changing B to 2 ns
also excludes SDDSD. With ready free, SDDDDDSD gives a violation.

## Clock sweep

[sweep.csv](sweep.csv) covers 13 B periods with and without backpressure.
For each row two independent PDR runs produce `data_hold` and `delivery`.
The 26 rows are variants of one design with `Early=1` and A at 10 ns.
Delivery can fail if B consumes before publication. Its earliest possible
consume edge is two B periods plus a positive phase offset after acceptance.
With B at 5 ns this is strictly after publication.

| Data-hold | Delivery | Cases |
| --- | --- | ---: |
| proven | proven | 6 |
| proven | violated | 3 |
| violated | proven | 10 |
| violated | violated | 7 |

The three stale reads with proven data-hold occur at B periods of 2, 3
and 3.2 ns with `ready` high. The received value can be stable and old.
Run `DATA_HOLD_SWEEP=1 python3 -B -m unittest test_sweep` to repeat all 52
proofs and check their traffic witnesses.

## Score data-hold against the fixed-period reference

```sh
python3 -B score.py /path/to/svlens > score.json
```

Each of the 26 sweep rows contributes one expected data_a to data_b path.
The two score sections use the same fixed-period PDR labels. The free-clock
section measures the effect of applying a broader model to that specific
reference. Its false positives need not be false under free clocks.
A missing path, duplicate match or unresolved result is counted separately.
Detection rate includes every reference violation in the denominator.
False-positive rate and precision use only decided paths. A zero denominator
gives JSON null. These scores say nothing about delivery or other designs.

## Reproduce data delivery

The [delivery contract](delivery.yaml) binds a source acceptance of `d` to
the updated `data_b` register on a destination `take`. With [stale.sgdc](stale.sgdc)
the first three destination edges after acceptance can occur before the
next source edge. The third edge can consume the old bit.

```sh
svlens cdc --top staged -G Early=1 staged.sv --sgdc stale.sgdc \
  --data-hold-periodic --data-delivery delivery.yaml --format json -o out
```

Expect exit code 2. Read `delivery_check.trace` in `out/cdc_report.json`
for the transfer failure and `hold_check.periodic` for the data-hold result.
To compare both properties with all 26 PDR labels and replay each delivery
failure, run the following with Verilator on PATH.

```sh
python3 -B replay_delivery.py /path/to/svlens --vcd-dir waves
```

The replay chooses a phase compatible with the reported edge order,
drives the inputs on the original RTL and checks every sample through the
first mismatch. Expect 10 VCD files, including `waves/staged-2000-high.vcd`.
Only the active edge spacing is significant. The narrow clock pulses in
the waveforms do not model duty cycle. The 16 passing delivery results
come from the formal checks.

## Fixed clock enables

[gated.sv](gated.sv) wraps the same sender and receiver with low-transparent
latch gates. With both enables held high from the initial low clock phase,
every primary rising edge passes through. The original sweep applies to
these gated endpoints. The regression uses 10/2 ns and 10/13 ns with
`ready` free and checks that releasing either enable removes this inference.

## Registered clock enables

[registered_gate.sv](registered_gate.sv) reduces the RC1 enable cases with
a source gate that opens after the first edge and a receiver gate that
passes every second primary edge. The [RTL replay](replay_gate.sv) drives
10 ns and 13 ns clocks with the first B edge 4.5 ns after the first A edge.
The source changes at 65 ns, between a B edge at 61.5 ns and capture at
74.5 ns. Run `python3 -B -m unittest test_replay.ReplayTest.test_registered_gate`
with Verilator to check these times. This is one concrete data-hold violation.
