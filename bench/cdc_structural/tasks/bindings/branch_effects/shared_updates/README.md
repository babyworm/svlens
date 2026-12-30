# Shared write addresses across a call

The same address update appears inline, in an automatic task and in an
automatic function. Each form runs in one clocked block. The task and
function write a bit of the module variable sel. The function's return
goes to unused[0] in a separate statement. Only the side effect can
influence the later indexed write.

The source FFs (p, d, t, u, a1, a0) launch on src_clk. At dst_clk, all
four saved lanes start at u. One lane takes d. The bypass q samples u
and snapshot samples saved[3]. Each mode specifies when that lane takes d.

* rise starts with {0, a0} and sets the high bit if p is one.
  It hits when p and a0 are one.
* fall starts with {a1, a0} and clears the high bit if p is one.
  It hits when both address bits are one and p is anything except one.
* low starts with {a1, 0} and writes p to the low bit.
  It hits when a1 and p are one.
* overwrite follows rise with an unconditional replacement of the high
  bit by t. Only t and a0 control the store.
* copy_before saves {0, a0} before the update. The store uses this copy
  and cannot touch lane 3. Both captures always equal u.
* copy_after copies the result of rise and then clears the original high
  bit. The store uses the copy, so it hits under the same conditions as rise.

For example, changing only p from source vector 010001 to 110001 changes
(q, snapshot) from 00 to 01 in rise and copy_after. Both vectors give 00
in copy_before. An X or Z address leaves lane 3 unchanged. An unknown
if condition skips the assignment.

## Reproduce the labels

The 18 circuits cover 216 launch and capture pairs, including 51 data,
33 control and 132 absent pairs. All live pairs cross clocks without
synchronization. Run these commands here with Python, Icarus and Yosys
with Slang. The unit tests use Python alone.

```sh
python3 -B test_shared_updates.py
python3 -B check_labels.py --save out
cd out/shared_updates_function_rise
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

The checker compares 4,096 four-state captures per circuit with the
predicate above and compares task and function captures with inline RTL.
It checks binary input flips, both Yosys frontends' SAT results for all
64 binary inputs, FF clocks, pin roles and binary netlist replays.
A process decoder can retain inputs on an unreachable lane in copy_before.
The report lists these pins under proc_only and counts X/Z differences
after synthesis separately. No svlens output enters the labels.
