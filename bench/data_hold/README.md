# Data-hold and delivery

[staged.sv](staged.sv) sends one bit under a toggle handshake. Both clock
domains use two flip-flops to sample the other domain's toggle. With
`Early=0` the request and payload are published together. With `Early=1`
the request is published one source cycle before the payload.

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
Each check also requires a reachable capture of 1 after reset.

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

[sweep.csv](sweep.csv) covers 13 B periods with and without backpressure.
Run `DATA_HOLD_SWEEP=1 python3 -B -m unittest test_sweep` to regenerate
the proofs and compare all 26 labels. These are variants of one design.
