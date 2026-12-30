# Task copy-out at a clock edge

Nine circuits check when task arguments change the caller's variables.
The CSV contains every pair of the three launch FFs (p, t, u) and two
receiver FFs (q, snapshot). Its 54 pairs include 25 data, 7 control
and 22 absent pairs. Local variables and intermediate assignments are
outside this count. All binary dependencies agree with the roles traced
from both D pins after Yosys proc.

## Expected captures

* out_read writes the first formal, then reads its actual a into the
  second formal. The caller still holds a = u until the task returns.
  out_swap exchanges the two caller values through output formals.
  inout_swap and inout_local exchange the copied arguments using a
  temporary, with module and block variables respectively. input_alias
  passes the same a as an input and an output. All five capture (t, u).
* inout_read copies the incoming a to the second argument before it
  conditionally replaces the first. The result is (t, u) when p is
  one and (u, u) otherwise.
* inout_partial starts from the caller's words and updates one bit.
  out_complete and inout_complete initialize both arguments inside
  the task without any caller defaults. All three yield (u, u) when
  p is one and (t, ~t) otherwise. The inversion keeps the two receiver
  FFs distinguishable.

## Unscored controls

The checker also records traces for four circuits outside the CSV.
The input sequence (p,t,u) is 010, 110, 001, 100, 011. The two unseeded
cases leave the first argument untouched when p is zero. After a prior
one and then a prior zero, out_unseeded returns X both times because
the automatic output is fresh. inout_unseeded preserves the earlier one
and zero. These captures depend on unknowns or prior state.

duplicate and duplicate_reversed bind two outputs to the same variable
and reverse their assignment order. The checker records which value
survives, checks the unrelated capture and gives no score for resolving
this alias.

## Reproduce

Run in this directory with Python 3.10 or newer, Icarus and Yosys with Slang.

```sh
python3 -B test_copyout.py
python3 -B check_labels.py --save out
cd out/copyout_out_read
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys native.ys
yosys -m slang slang.ys
```

The verifier checks 576 four-state RTL captures. It uses Yosys native
for all nine circuits and Slang for the four without inout arguments,
as the tested Slang frontend rejects those arguments. This yields 104
binary SAT checks and 208 binary netlist replays after proc and synth.
The summary lists X/Z discrepancies separately.
