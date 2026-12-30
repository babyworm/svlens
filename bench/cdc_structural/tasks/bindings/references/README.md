# Task reference arguments

A task input takes a copy when the call starts. A reference follows the
actual variable. Even a `const ref` reader can see writes made through a
different name during the same call. An earlier nonblocking assignment
keeps the value that it sampled.

[designs.py](designs.py) defines 18 scored circuits. Each has two source
FFs and two destination FFs. [labels.csv](labels.csv) lists 48 candidate
pairs, including 25 live paths. [controls.csv](controls.csv) adds 24 pairs,
including 12 live paths. These six controls first set `saved = p` and then
vary who updates the variable and when it is sampled. Both families enter
the pair benchmark. The 72 candidates include 36 data inputs, one selector
and 35 absent paths.

* `live_const` and `live_ref` read the new value through the reference.
  `copy` reads the old value through an ordinary input with the same actual.
* `before` samples on either side of a write to the actual. In `two_refs`
  the write goes through a second name for the same variable.
* `write_ref` exposes the write through the original variable. Checking the
  value of the formal alone would miss a lost update in the caller.

[contexts.csv](contexts.csv) adds seven separate controls for nested
calls to the same function, block-local variables and function writes
through references. The 28 pairs contain 16 data dependencies and 12
absences. These controls stay outside the main score.

## Reproduce

Run from the repository root with Verilator, Icarus and Yosys on PATH.

```sh
python3 bench/cdc_structural/tasks/bindings/references/check_labels.py --sat
```

Verilator runs the original task syntax and checks all 16 pairs of
successive binary launches. Each receiver samples after each launch.
A writable `ref` passed to a read-only task can trigger `MULTIDRIVEN`
in Verilator 5.055. This simulation keeps warnings visible with
`-Wno-fatal`. A compile error or a mismatch in any of the 800 captures
still fails the run. This comparison checks behavior only.
A separate inline version in `designs.py` spells out the expected receiver
inputs directly. Icarus checks all 16 four-state inputs on the inline RTL.
The checker flips one binary source at a time to confirm both present and
absent dependencies. With `--sat`, Yosys proves the four binary captures
per inline circuit and checks every pin after `proc -noopt`, `proc` and
`proc; opt`. Each netlist is also simulated. The SAT and X/Z experiments
cover the inline controls only. They do not prove reference semantics on
the original designs.

In a run with Verilator 5.032, Icarus 12.0 and Yosys 0.72+34
(`f91aacab1`), all 800 original binary captures matched. All 100 inline
SAT checks and 300 binary netlist captures passed. Four inline X/Z captures
differed after optimization.

Add `--compare-slang` to compare the original RTL lowered by Yosys
`read_slang`. The same build matched three designs (`discard`, `copy` and
`inner_call`). In 19 others the first mismatch included X on a binary
vector. The remaining three lost a write through a reference. For
example, `write_ref` produced 10 instead of 11 for 01. The checker reports
the first mismatch per design. This measures the behavior of that frontend
and synthesis flow on these examples. It does not measure CDC detection.

## State update through a whole-variable reference

[counter.sv](counter.sv) increments the caller's three-bit register
through a task reference. [counter_tb.sv](counter_tb.sv) visits each
starting value, checks wraparound and asserts reset between clock edges.
The bit model test separately checks every combination of the eight
states and the reset level, including each next bit and reset polarity.
The indexed write negative control still requires an unknown next value.

```sh
verilator --binary --timing --top-module tb counter.sv counter_tb.sv
./obj_dir/Vtb
```
