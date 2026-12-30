# Data-hold across opposite edges of a single clock

In selector and reverse, a late source change reaches the first receiving
FF. In source_high the receiving FF changes even though its source is
stable. In direct_half an apparent capture is impossible after reset
because the intervening clock edge always updates the acknowledge.

[The designs](designs.py) reuse the [guarded selector](../../cdc_structural/tasks/guard_domains/designs.py)
and the open_half_cycle module from [hold_rules.sv](../../../tests/cdc/hold/hold_rules.sv).
The latter uses [hold_tx](../../../tests/cdc/hold/payload_hold.sv). The
fixture spells its inverted clock edge directly as negedge clk_b.
All clocks are ideal digital signals. These labels concern specific
samples and give no physical setup, hold or metastability verdict.

## Read the labels

[Each CSV row](labels.csv) records six states. Times are in ps. The
previous receiver event P is at 25000, the opposite edge at 30000,
the source rise at 31500 and the next receiver event C at 35000.
Before P is the state at 24500. Follow is the next receiver event at
45000. Values include the updates at each event.

* For selector, reverse and source_high the four digits are src, sel,
  stage1 and stage2. Both receiving FFs use dst_clk. In reverse the
  receiver uses falling edges and the selector uses rising edges.
  The source period is 14000 and the destination period is 10000.
  Inputs change at 27000. The selector becomes 1 on the opposite edge.
* For direct_half the digits are data, ack, ack_n and data_b. Each
  8-bit data word is either 0 or 1. Reset is asserted from 100 to 2100.
  The source launches 1 at 3500. At P, ack changes to 1 after the
  receiver samples. At the falling edge ack_n copies ack. Before C
  they are equal, so the receiver declines the data.

Take is the receiver enable just before C. Dirty means the source
changed between P and C. Late is take AND dirty. Changed compares
the receiver after C with its value after P. In source_high, src_i
is fixed at 1 from startup. FF2 immediately before P can be either
value (marked `?`). The warmup fixes every observed value from P onward.

## Reproduce

Run from the repository root using Python 3.10+, Icarus and Yosys.
The reference run used Icarus 14.0 devel (eb2f75a2a) and Yosys
0.72+34 (f91aacab1). Choose a fresh output directory.

```sh
b=bench/data_hold/opposite_edges
python3 -B "$b/test_opposite_edges.py"
python3 -B "$b/check_labels.py" --save build/opposite-edges
cd build/opposite-edges/selector
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys proof.ys
```

The Icarus testbench makes no FF deposits. It samples one ps after
each event and writes replay.vcd. The text log names the event time.
The SAT check uses clk2fflogic and drives the pin levels at every
transition. It requires a model and checks each marked state with
arbitrary initial FF values. SAT VCDs use event indices. The directed
traces cover one choice of relative phase. Both tests reject moving
the selector or the acknowledge FF onto the capture edge.

The 26 SAT proofs and ten existence checks include two extra controls.

* In source_high, two models check both FF2 values before P. Two more
  use a different phase with the first source rise between the first
  two receiver rises. The unconstrained source FF can start at 0 or 1.
  Only the former produces a source transition. After the first launch,
  a constant src_i cannot produce another transition. A cold witness
  therefore depends on an initial value the RTL does not specify.
* In direct_half, for each possible ack after a rising edge, a model
  exists and SAT proves ack_n equals ack at the next falling edge.
  Neither changes again before the following rise. Reset establishes
  equality for the first rise. This argument requires the two edges
  to alternate and reset to stay released during the interval.
