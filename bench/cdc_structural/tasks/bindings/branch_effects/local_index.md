# Blocking copies of a packed write address

Each source FF (p, d, t, u, a1, a0) launches on src_clk. The testbench
then pulses dst_clk. The destination starts with four copies of u, writes
d to one lane, reassembles the four lanes in order and captures lane 3
or 1 in snapshot. A separate q always samples u. The two-bit selector
is a temporary, so each store uses the address at that statement.

The 14 variants cover direct and reversed wires, a local copy, replacement
before and after the store or copy, individual bit replacements, a guarded
replacement or store, and two successive copies. The chain_bit case changes
mid again after copying it to last. That change must leave last intact.
With forward and lane 3, the source vector 010011 produces (q, snapshot)
of 01. Changing a0 alone to get 010010 produces 00.

The CSV describes all 336 source and capture pairs in 28 designs. There
are 84 data paths, 62 controls and 190 absent pairs. Every live pair
crosses clocks without a synchronizer. The reference matches the effective
address to the observed lane. Unknown addresses preserve u and only a
definite one enters the true arm of an if.

Run from this directory with Python, Icarus and Yosys with Slang.

```sh
python3 -B check_local_index.py --save out
cd out/local_index_forward_r3
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

The checker compares all 4,096 four-state vectors per design to the RTL.
For all 64 binary vectors it checks one-source flips, both Yosys SAT
models and both process-lowered and synthesized netlists. It also checks
the launch and capture clocks and the roles at the process-lowered pins.
Netlist differences on X/Z vectors are counted separately because
synthesis can change four-state behavior. The checker runs independently
of svlens.
