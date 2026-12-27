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
