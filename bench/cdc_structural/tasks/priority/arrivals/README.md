# Task write priority and unequal fanout arrivals

The [parent suite](../README.md) checks the settled receiver after ordered
nonblocking assignments. This experiment also checks the muxes that Yosys
builds before Boolean optimization. Eight launch-to-capture pairs occur
only in that intermediate netlist. In three cases a transition of the
discarded source alone can produce a pulse in a branch-order model.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog (`iverilog`
and `vvp`) and Yosys with ABC on PATH. The reference run used Icarus 12.0
and Yosys 0.72+34 (`f91aacab1`). Other synthesis versions can generate a
different mux structure. All generated files go into a temporary directory.

```sh
python3 -B bench/cdc_structural/tasks/priority/arrivals/check_arrivals.py
```

[labels.csv](labels.csv) selects the 20 ordinary cases at `f9ffff1`,
including `statements`. The four limit controls and newer unlisted cases
are outside this sample. Importing labels requires only Python.

```python
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import cases

for case, captures in cases():
    for dest, capture in captures.items():
        print(case.name, dest, case.roles[dest], capture.pins)
```

## Settled values and structural paths

For each case, Icarus checks all 16 launch combinations over 0, 1, X and Z
against the [parent expressions](../labels.csv). A second experiment
independently drives the two guard reads and the two data values over all
16 binary settings. Yosys SAT checks all four binary launches and all
16 guard settings per case, leaving the initial receiver unconstrained.

Each of the 22 receivers has two candidate launch FFs (`p` and `t`).
The checker verifies the clock and launch wiring, then traces the receiver
D cone. A path through a mux select counts as `control`. Other paths count
as `data`. The labels `both` and `absent` mean both roles and neither role.

* `proc -noopt` and `proc` match the exact pin roles in this folder.
  They have 43 active pairs out of 44. Only `two_targets.t -> snapshot`
  is absent. Four retained data pairs also have an extra control path.
* `proc; opt`, `synth -top top -noabc` and `synth -top top` each match
  the settled set of 35 active pairs. Only the source set is compared
  here because optimization can move a mux arm into synchronous reset.
* [minimized.csv](minimized.csv) replaces just the task body for the eight
  discarded-source cases and three controls. These 11 variants preserve
  all 176 four-state launch results and pass 44 binary SAT checks.
  Their `proc` cones match the settled roles, with 16 active pairs out of 24.

Icarus also replays the five generated netlists. All 400 binary launches
agree with RTL. For the 240 inputs containing X or Z per stage, the numbers
of different receiver vectors were 110, 110, 105, 91 and 93 in the stage
order above. These differences are reported separately. A procedural
`if` with an unknown condition and a synthesized mux can propagate unknowns
differently. Binary optimization does not establish four-state equivalence.

## Branch-order experiment

For each of the eight pairs marked `removed`, the checker splits each
immediate launch fanout pin in a copy of the `proc` D cone. It preserves
all downstream logic, including XOR gates driving selects. Yosys `eval`
and Icarus agree on all 416 binary pin vectors. Rejoining each launch's
pins reproduces all four original binary results in every case.

Only one launch rises. The other stays at 0 or 1. For every permutation
of the moving pins, D settles after each arrival. Reversing a sequence
covers the corresponding falling transition. The script prints the first
witness for each qualifying fixed value, including the pin order and D
before and after each arrival.

* `solo_fixed` gives the held values of the **retained** source for which
  moving the discarded source can cause a static hazard. D starts and
  ends at the same value. In `guard_only`, hold `p=0` and raise `t`.
  If the data pin and first select arrive before the last select, D
  follows `0010`. The same hazard exists in `module_value` and `xor_shadow`.
* `other_fixed` gives the held values of the **discarded** source for which
  moving the retained source can cause a dynamic hazard. D changes more
  than once between different endpoints. In `live_guard` and
  `target_interleave`, holding `t=1` and raising `p` can give `0101`.
  Six cases have a dynamic witness. Only `xor_shadow` has both kinds.

The fields use `none`, `0`, `1` or `both`. Blank fields skip the arrival
experiment. The `select_tied_*` and `data_tied_*` fields repeat those checks
with all arrivals of the specified role simultaneous. Tying both groups
still permits data to arrive before or after selects.

| Pins tied by role | Static cases | Static orders | Dynamic cases | Dynamic orders |
| --- | ---: | ---: | ---: | ---: |
| Neither | 3 | 12/48 | 6 | 88/416 |
| Select | 0 | 0/24 | 4 | 14/100 |
| Data | 3 | 12/48 | 6 | 9/76 |
| Both | 0 | 0/24 | 0 | 0/28 |

All static witnesses require unequal select arrivals in this model.
Four dynamic cases still have a witness with selects tied because the
retained data can arrive through different branches. A dynamic witness
alone gives no evidence that toggling the discarded source causes a pulse.

Each count describes a particular intermediate circuit and an exhaustive
set of arrival orders. It gives no probability or false-positive rate.
All eight extra paths disappear in the optimized reference flows.
Assessing a physical crossing also requires the implemented cone, feasible
delays, pulse filtering, sampling window and protocol constraints.
