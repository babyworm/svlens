# Constant address bits at a blocking store

Every case first captures p, d, t, u, a1 and a0 on src_clk. At the next
dst_clk edge, four lanes start at u and one lane takes d. The bypass q
captures u while snapshot captures one lane. The 20 designs exercise
each selector update with two observed lanes. The CSV labels all 240
source and capture pairs, including 51 data, 19 control and 170 absent
pairs. All live pairs cross clocks without synchronization.

The expected address is independent of the RTL statements.

* low_half, fixed_high and fixed_chain select {0, a0}. Lane 1 can take
  d. Lane 3 always keeps u. The checker compares all three RTL traces.
* upper_half selects {1, a0}. fixed_low selects {a1, 0}, with lanes 3
  and 2 as the unreachable and reachable observations.
* literal always selects lane 3. copied keeps lane 1 in mid despite a
  later replacement of sel. A guaranteed hit removes the u path to
  snapshot, but q still depends on u.
* guarded clears the high bit only when t is exactly one. after changes
  the selector after the store. unlock replaces an earlier zero with p.
  These controls keep both observed lanes reachable.

An X or Z in the effective selector leaves every lane at u. For example,
with low_half and source vector 010011, (q, snapshot) is 01 for lane 1
and 00 for lane 3. Changing a0 alone gives vector 010010 and 00 for
both lanes.

Run from this directory with Python, Icarus and Yosys with Slang.

```sh
python3 -B check_constant_index.py --save out
cd out/constant_index_low_half_r3
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

The checker runs Icarus on 4,096 four-state stimuli per design and proves
the 64 binary captures per design with each Yosys frontend. It checks FF
clocks and pin roles, flips each binary source and replays the binary
vectors after process lowering and synthesis. Decoders may retain inputs
on lanes that can never be selected. The report lists those pins under
proc_only and counts netlist differences on X/Z separately. Neither
observation creates a labeled path. No svlens output enters these checks.
