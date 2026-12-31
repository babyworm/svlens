# Unequal arrivals at a packed write selector

This experiment reuses the 19 [parent circuits](../README.md). The
[settled FF-pair labels](../labels.csv) stay unchanged. A source that
never changes the settled output can still affect a temporary value
at the input of snapshot.

Run here with Python 3.10 or newer, Yosys and Icarus Verilog. No svlens
binary is required. Use a new or empty directory for saved results.

```sh
python3 -B test_arrivals.py
python3 -B check_arrivals.py --save out
```

## Replaying a witness

In out/correlated_inline_closed_high/proc/arrivals.json, look at
witnesses.static_p. With (p, d, t, u, a1, a0) initially 000111, raise
p and let the select for sel[0] arrive before the select for sel[1].
The address goes from 10 through 11 to 01. The settled outputs both
equal u, but the middle one takes d. The D sequence is 101.

Change just one held input, d, a0 or a1, to its opposite value.
The same transition and order now give 111. The trigger here is p.
The fixed inputs are conditions for this witness. Toggling one of
those fixed inputs alone need not cause a pulse.

Each stage folder contains the split JSON and Verilog, an Icarus
testbench and arrivals.json. Index i in cuts names the cell, input
port, lane and source FF of arrive[i]. The integer masks index table.
Each witness records the initial source bits, changing source, pin
order, masks and D trace. A condition witness also records the alternate
trace after flipping the named held source.

## What is checked

Each stage starts from the same RTL read by the native Yosys frontend.
The stages use proc -noopt, proc, proc followed by opt, synth -noabc
and synth. Icarus checks all 64 binary launch vectors on the original
RTL and each unsplit netlist. The checker verifies the FF clocks and
splits only the first loads of each launch FF in the snapshot D cone.
Downstream fanout remains shared. It follows individual lanes of
packed operators. Yosys eval and Icarus must agree on every binary
split-pin vector, including all rejoined launch values.

For each source with at least two loads, hold the other five FFs
fixed. Toggle one pin at a time in every order, allowing D to settle
between steps. All 64 starting vectors cover rising and falling
transitions. Sources with zero or one load have no split intermediate
state. The largest proc fanout is four loads of p in inline_guard,
giving 24 orders per starting vector.

[labels.csv](labels.csv) records one row per circuit and stage.

* pins and p_pins count all first-load pins and those of p.
* static lists moving sources for which D changes and returns to its
  starting value. dynamic lists those causing multiple changes between
  different endpoints. orders, pulses and multiple count all orders,
  orders with a static pulse and orders with a dynamic hazard.
* trigger lists settled-absent sources with their own static pulse.
  condition lists settled-absent inputs held fixed during a pulse
  caused by p. Flipping only that input must suppress the entire pulse
  for the same order without changing either endpoint. A blank means
  no witness in this model. These fields concern the path to snapshot.
* zero_controls counts p orders with d and u both zero. All 6,112
  keep D at zero. high_pulses counts p pulses when both are one,
  which can occur after gate mapping. The six onehot_1 and onehot_2
  proc cones are further negative controls with two p loads, 768
  orders and no static or dynamic hazard.

## Stage dependence

The reference run used Yosys 0.72+34 (f91aacab1) and Icarus 14.0
development build s20260301-1708-geb2f75a2a. Mapping can change with
the tool version. Across 95 cones the readers agreed on 8,886 split
vectors. The 27,136 orders include 2,092 static and 864 dynamic
witnesses. These counts give no probability or error rate.

At proc, closed_high, closed_low and guard each have p as a trigger
and d, a0 and a1 as conditions. The conditions for then_only and
else_only are a1 and a0 respectively. Each onehot_0 form adds a p
trigger and a d condition. This gives six trigger pairs and fourteen
condition pairs. The onehot_0 witnesses disappear after synth -noabc.
The final synth stage also loses the closed_low witnesses, leaving
two trigger pairs and eight condition pairs.

A witness demonstrates a possible binary sequence under independent
first-load arrivals. The model does not establish physical pulse
width, feasible delay order, filtering, metastability, or capture in a
sampling aperture. A missing witness cannot establish glitch freedom.

## Reproduce a diagnostic

Run these commands after creating the stage directories above.

```sh
python3 -B test_probes.py
python3 -B score_probes.py /path/to/svlens out --save result.json --strict
```

The [scorer](score_probes.py) evaluates each reported expression using
the one-bit operators in this fixture. It verifies all 64 settled launch
states, every change of D in the indicated order and, for a condition,
the experiment with that input flipped. A diagnostic is invalid if it
comes with a temporal data-hold counterexample. These checks apply to
the settled-absent sources with a warning. Use the [parent score](../README.md)
to count missed dependencies and extra graph paths.

The per-stage `_role` count asks if the source plays the same part in
any order or input assignment. The stricter `_replay` count requires
the reported fixed inputs, number of loads, D sequence and applicable
flipped sequence. Pin identifiers are local to each synthesis stage.
The scorer searches that stage's orders and records one matching order
if it finds one. It cannot prove that the same physical pin switched.
The `--strict` option requires at least one probe and a replay after
proc for every warning on a settled-absent source in this fixture.
