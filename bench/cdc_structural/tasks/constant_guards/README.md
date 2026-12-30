# Literal guards in automatic tasks

Each [circuit](designs.py) calls one of eight [tasks](choices.svh) with
`c` set to `1'b0`, `1'b1`, `1'bx` or `1'bz`. The source FF `src` runs on
`src_clk`. Local FF `here` and the output capture run on `dst_clk`.
At the rising edge, task outputs copy back to `dto` and, for the three
two-output forms, `dto_b`.

The [44 hand-written rows](labels.csv) specify one truth table per
output. Columns `d00` through `d11` give the captured value indexed by the
pre-edge pair `{src, here}`. An input is live if toggling it changes the
four-state result with the other input held fixed. A change to X counts.
Only `src_live` describes an influence from the other clock domain.

* Procedural `if` takes its true arm only for 1. The three `swap` forms
  exchange the data inputs in the false arm. For X or Z, only `dto_b`
  depends on `src`.
* Ordinary `case` uses exact matching. `case_z` matches the literal Z.
  It has no wildcards. `case_one` and `case_item` compare to 1 with the
  formal on opposite sides of the match.
* The ternary merges its arms on X or Z. Equal data bits pass through
  and unequal bits produce X, so both inputs affect the result.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog and Yosys
with the Slang plugin.

```sh
b=bench/cdc_structural/tasks/constant_guards
python3 -B "$b/test_constant_guards.py"
python3 -B "$b/check_labels.py" --save build/constant-guards
```

Each saved directory contains a standalone `top.sv`, testbench and
`trace.txt`. Each trace line gives the launch pair followed by the
captured output bits in port order. The testbench changes both external
data inputs before capture to expose paths bypassing the launch FFs.
Icarus 12 and 14 agreed on all 128 vectors across 32 circuits.

Only literal 0 and 1 guards enter synthesis. Native Yosys and Slang check
32 lowered netlists, including 44 output D pins across both readers.
Each of 128 SAT queries proves all outputs together after one abstract
transition. FF clock pins and polarities are checked separately.

X and Z guards have RTL labels only. The data bits are binary throughout.
These checks make no claim about synthesized X/Z behavior, timing,
metastability or CDC rule severity. The Z case item intentionally triggers
Verilator's `CASEWITHX` lint warning.
