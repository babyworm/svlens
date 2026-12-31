# Packed indices in an automatic function

Each [RTL file](rtl/) is a standalone `top`. The launch registers `p`, `t`
and `u` use `src_clk`. On the rising edge of `dst_clk`, the task samples
the last blocking write to the function result into `q`. The registers
have no synchronizer. The [12 labels](labels.csv) include one raw data
crossing per design and two absent paths. The unused argument `t` must
never control the result.

## Why the labels are fixed

The loop writes at `k = 0, 1, 2, 3, 4`, then exits at 5. The last write
tests a bit of `3'b100`. The left bound of a packed vector names its
most significant bit. In each case the test uses the smaller numeric
index. A one selects `p` and a zero selects `u`.

| Design | Packed range | Bit tested | Expected source of q |
| --- | --- | --- | --- |
| asc_bit_sel | `[0:2]` | `k[0]` | p |
| des_bit_sel | `[2:0]` | `k[0]` | u |
| asc_bit_sel_lo | `[2:4]` | `k[2]` | p |
| des_bit_sel_lo | `[4:2]` | `k[2]` | u |

## Reproduce

Run in this directory with Python 3.10+, Icarus Verilog, Yosys and the
Yosys Slang plugin. The second command adds a Verilator RTL replay
and records the Yosys native frontend observations.

```sh
python3 -B check_labels.py
python3 -B check_labels.py --native --verilator --save out
cd out/asc_bit_sel
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

The checker compares the CSV with the final counter bits. Icarus replays
all 64 combinations of 0, 1, X and Z per RTL design. A source edge precedes
a destination edge. The Slang pass checks the four rising-edge registers,
their clocks and D pins, then uses Yosys SAT to prove the sampled value
for all eight binary launch states. Icarus replays the same binary inputs
on the netlist. These checks establish data dependence under this sampling
order. They do not model analog metastability.

## Native frontend observations

`--native` reports the Yosys version, matching inputs and differing
binary outputs from `read_verilog -sv` separately. Agreement, disagreement
and native frontend errors do not affect any label or the reference checks.

With Yosys 0.72+34 (`f91aacab1`), the native netlist selected `u` in
`asc_bit_sel` and `p` in `des_bit_sel_lo`. Each differed on four of eight
binary vectors. For `(p,t,u) = 001` the native outputs were 1 and 0,
respectively. The expected outputs were 0 and 1. The other two netlists
agreed on every binary vector. Icarus 14.0 (`eb2f75a2a`) and Verilator
5.055 (`5e643a06f`) agreed with the reference on all four RTL designs.
