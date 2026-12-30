# A conditional function write and an automatic task

These 68 self-contained SystemVerilog designs test which value reaches a
register when an automatic function changes a module variable. Each design
has three launch registers and two receivers. The [labels](labels.csv)
cover all 408 ordered pairs, including local data and control paths.

## Reproduce

Run these commands in this directory with Python 3.10+, Icarus Verilog,
Yosys, ABC and the Yosys Slang plugin on PATH. The reference run used
Icarus Verilog 14.0 (eb2f75a2a) and Yosys 0.72+34 (f91aacab1).

```sh
python3 -B check_labels.py --save out
cd out/direct_after_src
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

The [checker](check_labels.py) verifies the CSV against the generated
cases, then runs all RTL simulations, proofs, pin checks and netlist
simulations. Omit `--save out` for temporary files. The remaining commands
replay a single example from the saved files. None of these commands calls
a CDC tool.

To extract the design and labels using only the Python standard library,
run this snippet from the same directory as [designs.py](designs.py).

```python
from designs import cases

case = next(c for c in cases() if c.name == "direct_after_src")
print(case.rtl, case.pin_roles, list(case.labels))
print(case.expected("0", "0", "0"))  # {q, snapshot} == 01
```

## Why each result is fixed

The 20 scalar cases start the destination process with `saved = u`. The function returns
`u` and writes `p` to `saved` when `t` is 1. For 0, X or Z it writes
`~p`. Both branches execute a blocking assignment. The function is called
once with three plain register reads. No other argument can change
`saved`, and no other process reads or writes it.

* In `direct`, each branch writes `saved` directly. In `local`, each
  branch assigns an automatic variable and the next statement copies it
  into `saved`. The variable is always assigned before use.
* In `before`, the caller schedules `snapshot <= saved` before evaluating
  the function. That nonblocking write captures the original `u`.
* In `inside`, the function supplies the sole input to the task. Its
  side effect is complete when the task samples `saved`. In `after` the
  caller samples it once the task returns.
* In `inner`, the function is evaluated on the right side of the task's
  write to `q`. In `temporary`, the task first assigns the function
  result to an automatic variable. Both calls finish before the caller
  samples `saved`.

The `q` receiver always samples `u`. The `snapshot` receiver samples
`u` in `before`. It receives data from `p` and selection from `t` in
all other cases. For example, changing binary inputs `000` to `001`
changes only `q` in `direct_after_src`. Changing `000` to `010` or
`100` changes only `snapshot`. In `direct_before_src`, `000` to
`001` changes both receivers.

## Writes to one bit of a shared vector

The 48 additional `lane_cases()` initialize both bits of `saved` with
`u`. The function updates only one fixed bit on either arm. The caller
or task reads either the written bit, which depends on `p` and `t`, or
the untouched bit, which still carries `u`. The selected bit and its
neighbor exchange places in each of the `[1:0]`, `[0:1]` and `[7:6]`
ranges. These cases use asynchronous launches and all call sites except
`before`.

The `cases()` iterator still yields the 20 scalar designs. The CSV
lists their 120 pairs first, followed by the 288 vector pairs. Select
these groups separately when comparing earlier measurements.

## Score definitions and checks

The `_src` variants launch all signals on `src_clk`. In `_dst`, `p`
and `t` use `dst_clk` with the receivers. Both groups keep `u` on
`src_clk`. The clocks are assumed asynchronous. A `raw` alert labels
a direct unsynchronized crossing. An `absent` alert covers same-clock
paths and missing paths. The separate `role` field distinguishes them.
There are 160 alert positives, 248 alert negatives, 136 data edges,
40 control edges and 232 absent edges. The two targets define the score.
The scratch variable `saved` is outside those pairs.

1. Icarus checks every combination of 0, 1, X and Z against an
   independent expression, for 4,352 RTL captures in all. Two destination
   edges allow same-clock launches to reach the receivers.
2. Both Yosys frontends check the launch D pins, clocks and receiver D
   cones after `proc`. A mux select is a control. Logic minimization can
   later implement this function with an XNOR.
3. Each frontend proves both sampled outputs for every binary launch
   state with `sat -seq 2`. The 1,088 proofs leave other initial register
   values free. SAT checks a single simultaneous register update. Clock
   relationships come from the independent pin checks.
4. Icarus replays both the `proc` and `synth` netlists. All 2,176 binary
   captures must match. A one-bit input change must affect exactly the
   receivers indicated by the labels. X/Z differences in synthesized
   logic are counted separately. In particular an unknown selector can
   propagate X through a mux even when an RTL `if` takes the false arm.

The labels describe structural dependencies and the values sampled at a
clock edge. They make no claims about analog metastability or protocol
safety.

## Branches that write different bits

Run the 28 [split-write designs](split.py) and nine gap controls
separately from the original 68 designs. The [fixed labels](split_labels.csv) use the same six pairs
and the same simulators, pin checks and SAT proofs per design.

```sh
python3 -B split.py --save out
cd out/saved_after_src_1_0_read_1
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

Both bits start at `u`. When `t` is one the function writes `p` to
the left bit. Otherwise it writes `~p` to the right bit. The untouched
bit keeps `u`. A read of either bit after the update therefore needs
both data inputs and the control. On X or Z the procedural `if` takes
the right-bit write. Synthesized muxes can differ on unknown inputs.

* In `saved`, the function returns `u` to `q`. The caller or task
  samples the shared bit into `snapshot`. In `before` that sample
  precedes the call, so both receivers get only `u`.
* In `argument`, the function writes its input copy. In `local`, it
  writes a private variable. In both, `q` receives the selected bit
  and `snapshot` receives only `u`.

The 24 main designs read both positions of `[1:0]` across four call
sites and three storage locations. Three `[0:1]` controls launch
`p` and `t` on `dst_clk` and keep `u` asynchronous. Together with the
`before` control there are 104 raw alerts, 64 alert negatives and 168
graph labels (83 data, 27 control, 58 absent). The two receivers
define the label set. A temporary register left by `proc` for a
blocking assignment is outside it.

The nine gap controls write only the ends of `[3:0]`, `[1:4]` or
`[6:3]` and read an interior bit. All four bits start at `u`.
Only `u` reaches either receiver. Check the 18 active data paths
and 36 absent pairs separately. The branch condition cannot change
the sampled middle bit.
