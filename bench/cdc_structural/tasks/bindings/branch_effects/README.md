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

## Overlapping writes

[overlap.py](overlap.py) uses the same clocking and task call sites as
`split.py`. Each of the 51 main circuits observes one declared subscript
in the caller's `saved`, the function's input copy or its local variable.
The function call is on the right side of the task's nonblocking write.
Each row below gives the two assignments and the bit positions they share.

| Pattern | Then write | Else write | Written by both |
| --- | --- | --- | --- |
| middle | `[3:2]` | `[2:1]` | 2 |
| unequal | `[1:3]` | `[3:4]` | 3 |
| whole_then | whole `[7:4]` | `[6:5]` | 6, 5 |
| whole_else | `[1:2]` | whole `[0:3]` | 1, 2 |

The hand-written table in `PATTERNS` gives the two possible values at
each subscript. At a shared bit, the alternatives are `p` and `~p` in
either order. Selection depends on `t` and the previous `u` cannot
reach this bit. A one-sided write keeps `u` on the other branch.
Some one-sided writes use a literal so that following a neighboring
mux input would incorrectly introduce `p`. An untouched bit keeps
only `u`. For example, `middle` bit 2 selects `~p` on one and `p`
on zero, X or Z. Bit 0 always holds `u`.

Three `after` controls clock `p` and `t` with the destination. Three
shared-variable controls check the sample before the call, inside the
task and after a temporary assignment. The [342 labels](overlap_labels.csv)
cover 178 raw alerts and 164 negatives. The graph has 134 data paths,
50 controls and 158 absent pairs.

```sh
python3 -B overlap.py --save out
cd out/middle_saved_inner_src_3_0_read_2
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

Icarus checks 3,648 four-state RTL captures. Each Yosys frontend checks
the register pins, proves 456 binary captures with SAT and replays both
netlists. The pin walk follows the observed output lane through vector
muxes. RTL and netlist differences on X or Z are counted separately.

## Indexed writes to a local variable

The [30 indexed cases](dynamic_index.py) give the two payloads `p`
and `d`, the branch selector `t`, the initial bit `u` and each address
bit `a0` through `a2` separate launch FFs. Only the address bits in use
are declared. The address is unsigned and `a0` is the least significant
bit. The local vector starts filled with `u`. The function updates a
fixed bit with `p` when `t` is one. Otherwise it writes `d` at the index.
The selected bit goes to `q`. The second receiver `snapshot` always
samples `u`.

The 12 main designs cross `inside`, `after`, `inner` and `temporary`
with one-, two- and three-bit addresses. In the controls, a fixed write
can miss the observed bit and a narrow address can never reach it.
An out-of-range address or an address containing X/Z leaves the prior
value intact at RTL. A procedural `if` selects its else arm on X/Z.
The initial bit reaches `q` in 26 designs. In two `pre` controls it is
cleared before the conditional. In two `post` controls a final write
of `p` supersedes both branches.

Both receivers use `dst_clk`. All launches use `src_clk` except in
`dst`, where the two payloads and selector use `dst_clk`, and in
`addr_dst`, where the address FFs use `dst_clk`. The [358 labels](dynamic_index_labels.csv)
cover 173 raw crossings and 185 negatives. The graph has 104 data
paths, 77 control paths and 177 absent pairs.

```sh
python3 -B check_dynamic_index.py --save out
cd out/inner_src_w3_n4_f3_r3_u
iverilog -g2012 -s tb -o sim top.sv tb_binary.sv
vvp sim > rtl.txt
yosys -m slang slang.ys
yosys native.ys
```

The checker replays all 193,536 four-state RTL captures in Icarus,
including 119,424 attempts with an unknown index. Each Yosys
frontend checks clock and data pins, proves all 2,144 binary launch
states with SAT, and replays both netlists. This includes 80 attempts
to write out of range. The testbench applies a source edge and two
destination edges to settle same-clock launches. Each SAT proof
advances all FFs once from the specified launch state.

The checker uses the unmodified `proc` netlist for pin roles and
lowers `$bwmux` for simulation. The selector of a bitwise mux or the
shift amount is a control. In four designs a one-bit address can
select only bit 0 or 1. A structural walk can still reach a higher
bit through a four-bit decoder or shifter. The checker reports these
extra pins in `proc_only`. The labels require binary influence, checked
by flipping each input on RTL and both netlists. Netlist X/Z differences
are counted separately.

### Coverage stops and retries

Run `python3 -B check_indexed_stops.py` with Icarus. Four call sites
each use a 4,096-bit variable with a 12-bit index. Exhaustive binary
replay covers 262,144 captures. The default expression budget stops
expansion. With `--deep-tasks`, the graph should include 12 address
controls, a branch control, both payloads, the retained data and the
independent snapshot. A missing path still counts as missing when the
tool provides a coverage notice.

Four more cases call a function with a side effect on the right of
the indexed write. Replaying 256 inputs checks the sampled values.
Expanding the same call once per bit could duplicate its effect.
In both budget modes `Setup_task` points to the indexed write and its
caller. These controls are separate from the scored pair counts.

### Optional simulator comparison

From the same saved case run the following commands.

```sh
verilator --binary --timing --top-module tb -Wno-fatal top.sv tb_binary.sv
./obj_dir/Vtb | grep -E '^[01]{7} ' > verilator.txt
diff -u rtl.txt verilator.txt
```

Verilator 5.055 (`5e643a06f`) warned about index truncation and differed
on four of 128 binary states in this case. At `p,d,t,u,a2,a1,a0 = 0001111`
it sampled zero into `q`. The three-bit index is 7 and the vector ends
at 3. Icarus 14.0 (`eb2f75a2a`) and both Yosys 0.72+34 (`f91aacab1`)
frontends retain the previous one. This version-specific observation
is outside the label checks.

### Signed addresses and declared bounds

The separate `range_cases()` suite covers 12 designs and 142 FF pairs.
Run it from this directory with the following command.

```sh
python3 -B check_dynamic_index.py --ranges --save out
```

`bare` writes the indexed bit unconditionally. `guard` writes only
when the selector is one and has no else arm. `mixed` selects between
a fixed and an indexed write, including on the one-bit vectors
`[1:1]` and `[-1:-1]`. In case names `m2` denotes index −2.

The address denotes an RTL index in either declaration direction.
For `saved[5:2]`, address bits `10` select bit 2 when unsigned and
denote −2 when signed. A signed two-bit address cannot reach any bit
of that vector. The previous data survives even when the guard is
true. The same reasoning applies to an unsigned address and an
entirely negative range. A reachable fixed write remains live.

The checker exercises 46,080 four-state RTL captures, including 22,400
attempts with an unknown address. Each frontend proves 736 binary
states, including 288 attempts outside the declared range. The same
pin checks, binary influence checks and separate X/Z counts apply.

### Indexed writes to shared storage

Run the 18 shared designs and their 204 launch and capture pairs with

```sh
python3 -B check_dynamic_index.py --shared --save out
```

Each destination edge initializes the module variable `saved` from `u`.
The function returns `u` through `bypass`, so only `u` reaches `q`.
The second FF, `snapshot`, reads one bit of `saved`. The two payloads
`p` and `d`, branch selector `t`, prior value `u`, and address bits
`a1` and `a0` are independent launch FFs in the two-bit cases.

In `inside`, the function argument completes before the task samples
`saved`. In `after`, `inner` and `temporary`, the caller samples it
after the task. A `before` sample sees only the old value. The `pre`
control clears the observed lane before the call. The `post` control
overwrites it with `p` after the call. No case needs a previous cycle's
value of `saved`.

The `dst` cases launch `p`, `d` and `t` on the destination clock.
In `addr_dst` only the address launches on that clock, and `same` puts
all launch FFs there. The graph has 56 data and 35 control pairs.
Seventeen are same-clock, leaving 74 raw CDC alerts and 130 quiet pairs.

The checker replays 55,296 four-state RTL captures and proves 960 binary
launch states per frontend. These include 64 out-of-range attempts in
the signed-address case with `saved[5:2]`. Before optimization, a decoder
can still reach a bit whose address cannot be represented. The checker
records those extra pins separately and tests actual binary influence.

## Shared selector writes

[30 automatic tasks, functions and inline controls](shared_updates/README.md)
check when the caller observes a partial assignment to the packed index.
The 360 labels include earlier and later copies and overwrites, including
a return to the same word. Where the function returns zero to a separate
bit, an alert to that bit is an unexpected endpoint outside the matrix.

## Opposite branches writing one selector

[19 correlated selector designs](correlated/README.md) cover 228 FF
pairs. One branch updates the high address bit and the other updates the
low bit. The labels measure the sampled RTL value after the blocking
writes. An asynchronous guard that reaches two decoder inputs may
still arrive at different times. Check the reported arrival evidence
separately before dismissing a warning.
