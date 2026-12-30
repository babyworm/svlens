# Destination stages and assignment order

These 12 one-bit crossings isolate when `stage2 <= stage1` reads the old
value of `stage1`. Both statements execute in one destination `always_ff`.
`write_first` writes `stage1` before the read. `read_first` reverses them.

| Write to stage1 | Write first | Read first |
| --- | --- | --- |
| Blocking `=` | 1 stage | 2 stages |
| Automatic task output copied on return | 1 stage | 2 stages |
| Nonblocking `<=` | 2 stages | 2 stages |

Each row runs with direct data and a guarded input. At destination edge
`k`, let `D[k]` be the pre-edge source FF value. In guarded cases the
destination FF `sel` must already be high, otherwise `D[k]` is zero.
Every case has `stage1[k] = D[k]` after the edge.

* With one stage, the blocking assignment or task return makes the new
  value visible immediately. Both D pins receive `D[k]` and `q[k] = D[k]`.
* With two stages, the read precedes the update. A nonblocking write
  schedules its update after the read in either order. The second D pin
  receives the previous stage1 Q, so `q[k] = D[k-1]` from the second edge.

`labels.csv` records the predecessor and number of serial destination
registers between `src` and `q`. The selector and launch FF are excluded.
The four single-stage cases lack a second sampling edge. Even the eight
two-stage cases need separate checks for physical timing, metastability,
glitches, data-hold and protocol requirements. No CDC verdict is assumed.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog, Yosys
with the Slang plugin, SymbiYosys and ABC on PATH.

```sh
b=bench/cdc_structural/tasks/stage_order
python3 -B "$b/test_stage_order.py"
python3 -B "$b/check_labels.py" --save build/stage-order
```

`designs.cases()` generates each `top.sv`. Omit `--save` for a temporary
run. A saved run keeps each circuit's testbench, traces, netlists and proofs.

* Icarus runs 480 vectors with separated clock edges, varying old stage1,
  source data and the optional selector over 0, 1, X and Z. The procedural
  `if` takes its zero branch for X and Z. Formal checks use binary values.
* Native Yosys and Slang check 24 netlists after `proc`. They verify clock
  pins, the stage2 D driver and output wiring. In the tested Yosys version
  `opt` merges the parallel copies. This optimization can vary by tool version.
  Each frontend also proves 72 transitions before optimization, covering
  both old stage1 values for every fixed input combination. SAT advances
  all FFs together for this single transition.
* SymbiYosys uses native Yosys and ABC PDR with independent clocks for 12
  unbounded history proofs. Only the monitor's validity counter is initialized.
  The checks apply after enough destination edges and require no progress
  from either clock.
* The tests reverse each blocking and copy-out pair against its original
  label. Simulation, pin checks and PDR must reject all eight swaps. Separate
  mutations invert the selector and move it to the source clock.

Verified with Icarus 12 and 14, Yosys 0.72+34, Slang 12.1.0 and SBY 0.71.

## How many bits read the first stage?

[readers.csv](readers.csv) lists the four D pins of z from low to high.
A number names a bit of the first receiving register s. A dash means
zero. Repeating an index makes two or more RTL readers of that bit.
The table covers single-bit placement, broadcast, a rotation, one
duplicate in a mixed word and straight copies. No pin should see an
additional registered step through t.

[readers.py](readers.py) emits each circuit with inline assignment, task
output, direct task write and ref argument. Run here with Python 3.10+.

```sh
python3 -B check_readers.py --save out
python3 -B check_readers.py --refs --save out-ref
python3 -B check_readers.py --refs --simulator verilator --save out-verilator
```

Icarus 12 handles the first command (18 designs). Use Icarus 14 with
reference ports or Verilator with timing support for all 24. Each replay
changes the launch value between receiver edges and checks every bit
against the previous value for 16 input words. For the 18 non-ref
circuits Yosys native and Slang also check the FF clock and D pins
before identical flops can merge. The native reader rejected ref ports
in our run and Slang tied one ref result to unknown values. The six ref
cases have simulation evidence only. Counts here describe RTL readers.
Physical replication and metastability require separate checks.
