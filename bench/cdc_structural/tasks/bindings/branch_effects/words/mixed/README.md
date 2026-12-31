# Task body writes and output arguments on the same edge

The caller starts with a = t and b = u on dst_clk. The update task can
change a and b directly. Its output ob is a separate variable until
return, when the caller receives its final value in b. The two destination
FFs sample (q, snapshot) = (a, b) after the call.

The CSV covers 14 circuits and 84 pairs from the three src_clk launch FFs
(p, t, u) to the two dst_clk capture FFs. The labels include 29 data,
3 control and 52 absent pairs. Assignments to temporary a and b are outside
this count. Every scored receiver has a distinct, nonconstant value over
the eight binary inputs.

## Original receiver check

In [task_branch_outputs.sv](../../../../../../../tests/cdc/basic/task_branch_outputs.sv),
`t_modw` writes `m_w` directly and copies the same data into `q_modw` at
return. Both feed the XOR on `ox[4]`. The checker verifies both D and
clock pins after `proc` on the unmodified file. Both D pins read `a10`
and both sample on `clk_b`. Count two structural paths from one launch.

A two-state SAT check proves that the XOR is zero after one shared
capture from arbitrary initial FF values. Both tested readers reduce
it to zero at `opt`. A nonzero RTL path count does not predict a
post-synthesis defect. This digital check assumes equal samples and
cannot establish analog behavior. These original pins are separate
from the 84 labels.

## Capture rules

* blocking seeds a and b with two assignments. chained does so through a
  previous task call. Both update a directly and return b through ob,
  giving (p, u). The plain control returns both through output arguments.
  The control site removes just the write to a, giving (t, u).
* before saves a in ob before updating a. input_alias passes that same
  earlier value into the task. Both give (p, t). output_input uses b as
  both an input and an output and gives (u, p).
* before_guard and after_guard differ only in when they read a. Both
  capture p into q. If u is one, snapshot takes t before the update and
  p after it. Otherwise snapshot takes zero. In guard a takes p only when
  u is one and keeps t otherwise. Its snapshot always takes t.
* same and same_late write b directly and read it into a. Copying out ob
  then replaces the body write to b. Both yield (p, u), regardless of
  when ob was set. same_snapshot saves p in ob before changing b again,
  giving (u, p). same_inout copies u into the formal at entry, writes
  b directly, then reads the formal and returns t. It gives (u, t).

Two extra controls bind both output arguments to b and reverse their
assignment order. They are outside the CSV. The checker records each
reader's result without prescribing which output wins.

## Independent checks

Run here with Python 3.10 or newer, Icarus and Yosys with Slang.

```sh
python3 -B test_mixed.py
python3 -B check_labels.py --save out
cd out/mixed_chained
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys native.ys
yosys -m slang slang.ys
```

The verifier compares 896 four-state RTL captures against the rules and
384 captures across equivalent circuits. It checks binary input changes
and traces data and selector pins from each D input in Yosys proc. The
native frontend checks all 14 designs. Slang checks 13 because the tested
version rejects inout task arguments. This gives 216 SAT checks and 432
binary replays after proc and synth. Netlist X/Z differences are reported
separately. The tests also confirm that removing or reordering a write
changes the capture at (p, t, u) = (1, 0, 1) in both readers.
