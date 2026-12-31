# Selector arrivals at a receiving FF

Run the independent checks from the repository root with Python 3.10+,
Yosys and Icarus Verilog. No svlens binary is needed.

```sh
python3 -B bench/cdc_structural/tasks/bindings/boundaries/arrivals/check_arrivals.py
```

Use `--save DIR` with a new or empty directory to inspect each original
design, split netlist, Icarus testbench and `arrivals.json`. Each JSON
file lists the first fanout pins, the truth table indexed by
`{p, arrival[1:0]}`, and witness tuples giving the fixed payload, starting
mask, pin order, outcome and sequence of [D value, parallel selects].

[labels.csv](labels.csv) fixes nine [parent designs](../README.md) and
two binary pulse controls. All have the same settled D for both values
of `t`, namely `p` XOR `invert`. The stage columns count the immediate
load pins of the launch FF `t` in the combinational cone of `q.D`.
The four independent Yosys runs use `proc -noopt`, `proc`, `proc; opt`
and `synth -top top`. Results can depend on the synthesis version.
The reference run used Yosys 0.72+34 (f91aacab1) and Icarus 12.

Hold `p` fixed. Drive independent copies of `t` only at these pins.
Try both transition directions and every order of changing the pins.
Check the settled endpoints of each order before examining the middle
values. In the last three columns, each digit is a value of `p` for
which at least one order exhibits that outcome at a two-pin stage.
A blank means none.

* `pulse` records a binary change and return. The two controls have
  a low pulse when `p=1` or a high pulse when `p=0`, respectively.
* `unknown` records an X, including an unassigned local or the default
  arm when neither decoder selects data.
* `overlap` records simultaneous selects on a parallel mux. Its emitted
  Verilog can pick a definite value even when the selects violate the
  one-hot condition. Do not count that value as a binary pulse.

Across the 11 circuits, the 44 stage instances cover 232 orders.
Before optimization three parent circuits produce X and two of those
also have overlapping selects. Neither observation proves a binary
pulse. Both pulse controls retain their witnesses at all four stages.
A removed selector or a single load has no split-pin intermediate
state here. This experiment does not model cell internals, path delays,
pulse widths, metastability or any sampling aperture. These are
secondary observations on overlapping examples, outside the FF-pair
score.
