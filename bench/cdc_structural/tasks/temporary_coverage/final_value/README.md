# Which value reaches the destination D pin?

Ten designs sample four independent source FFs p, t, u and v on src_clk.
On a later dst_clk edge the destination process assigns q with a blocking
write, takes `snapshot <= q`, then writes q again. Only this process
writes q. Every q assignment is blocking. There is no concurrent reader
of q at this edge.

The snapshot always captures the initial assignment, t or {t,u}.
The final q depends on which bits the later statements write and read.

* In whole and ifelse every path overwrites q. In guard the missing
  else preserves t when p is false. In read and if_read an XOR uses t.
* In union and union_concat both bits are replaced and q becomes {v,p}.
  In union_one, q[1] retains t. In union_high, q[0] retains u.
  In union_read both bits are written, but the new high bit uses t XOR v.

[labels.csv](labels.csv) lists the source FFs of each D input by bit
index. Only q[0] can have a mux select. Sources absent from both the
data and control lists do not affect that bit. The five scalar designs
omit bit 1. At word granularity, 39 of the 80 source/output pairs are
live. A pair is live if changing just that source can change the sampled
word for some binary assignment. Distinct outputs can share storage
after synthesis, as do q[1] and snapshot[1] in union_one.

## Reproduce

Run here with Python 3.10+, Icarus and Yosys with Slang. Choose a fresh
directory for the artifacts. The oracle works without svlens.

```sh
python3 -B test_final_value.py
python3 -B check_labels.py --save out
cd out/ifelse
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys native.ys
yosys -m slang slang.ys
```

Each trace prints p,t,u,v followed by q and snapshot, most significant
bit first. Icarus checks all 256 four-state inputs per RTL design,
launching and capturing on separate rising edges. For each Yosys
frontend the verifier checks the clocks and the data/select paths of
30 destination bits after proc. The 160 binary SAT proofs fix the
source FFs and leave prior q and snapshot free. One abstract FF update
must produce both reference words. The checker also compares binary
sensitivity at each bit in RTL and after proc and synth.

The reference run used Python 3.14.4, Icarus 14.0 devel
(s20260301-1708-geb2f75a2a-dirty), Yosys 0.72+34 (f91aacab1) and Slang
12.1.0+42710c788. Both frontends agreed on every binary vector.
At both netlist stages each frontend differed from RTL on 184 inputs
with p equal to X or Z. There were 80 in ifelse, 80 in guard and 24
in if_read. A procedural if takes the false path for an unknown select,
while a simulated mux can return X. These differences are counted
separately.

Icarus 12.0 stable agreed with the same RTL on all inputs. It reported
168 differences per netlist stage and frontend (72, 72 and 24). For
the 16 differing vectors the mux select is X or Z and both data inputs
are Z. The emitted ternary returns Z with 12.0 and X with the tested
14.0 build. To inspect an example compare the x0zz row in
`ifelse/top.txt` and `ifelse/native_proc.txt` for each simulator.
These measurements are outside the binary labels. The proofs cover
one update and establish no metastability, timing or data-hold verdict.
