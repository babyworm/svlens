# Automatic functions in task arguments

These 21 original SystemVerilog designs pass function results to tasks
with multiple inputs. The functions in this group read only their inputs
and have no side effects. The launch FFs `p` and `t` use `src_clk`.
The task writes `q` and sometimes `snapshot` on `dst_clk`. Both possible
sources are labeled for each of the 41 receivers.

For example, `actual_left` passes `pick(p, t)` as the first argument and
`t` as the second. The function returns only its first input. The correct
paths are `p -> q` and `t -> snapshot`. Both opposite pairs are absent.

## Reproduce

Run from the repository root with Python 3.10+, Icarus Verilog and Yosys.
Omit `--sat` for just the four-state RTL checks. The [label checker](check_labels.py)
does not invoke svlens. The optional [comparison](compare.py) uses the
[pair scorer](../../../score/README.md) and accepts any local svlens executable.
Add `--extended-checks` to compare that mode or `--json` for individual pairs.

```sh
python3 -B bench/cdc_structural/tasks/bindings/actuals/check_labels.py --sat
python3 -B bench/cdc_structural/tasks/bindings/actuals/compare.py ./build-release/svlens
```

Importing the [generated RTL](designs.py) needs only Python. Each
`case.rtl` is a self-contained design.

```python
from bench.cdc_structural.tasks.bindings.actuals.check_labels import cases, controls

for case in cases("actual_nested"):
    print(case.name, case.values, case.roles, case.pin_roles)

for case in controls():
    print(case.family, case.name, case.sources)
```

## Pure calls

[labels.csv](labels.csv) contains the four-state receiver expressions
and all 82 candidate pairs. There are 43 data, 4 control and 35 absent
pairs. The [stage checks](../boundaries/check_stages.py) require identical
roles at `proc -noopt`, `proc` and `proc; opt`.

| Family | Cases | Active / total pairs | What changes |
| --- | ---: | ---: | --- |
| `actual_slots` | 8 | 16 / 30 | First or last argument, permutation, copies, overwrite, unused result, constant and XOR |
| `actual_nested` | 5 | 10 / 20 | Repeated function, ignored nested expression, wrapper, task body and inner task call |
| `actual_guards` | 4 | 12 / 16 | A selector inside a function, task or nested call also drives another receiver as data |
| `actual_width` | 4 | 9 / 16 | Lane selection and sign or zero extension from a two-bit return into a four-bit input |

Icarus checks 336 RTL vectors over 0, 1, X and Z. Yosys SAT checks the
84 binary launch states and 32 probes that force only the selector reads.
All 252 binary netlist simulations agreed with RTL in the reference run
using Icarus 12.0 and Yosys 0.72+34 (`f91aacab1`). Each stage also saw
252 vectors containing X or Z. The numbers of receiver differences were
0, 8 and 24 respectively. The RTL expression `Z ^ 0` yields X. Removing
the XOR passes Z through. Mapping a mux to a synchronous reset can also change
unknown propagation. The checker reports those differences separately.

## Effects and order

[controls.csv](controls.csv) labels five deterministic controls separately
from the pure calls. They add 80 RTL vectors, 20 binary SAT checks and
60 binary netlist simulations.

* `unused_result` consumes a write by a function that returns a constant.
  Removing the unused argument would lose the path from `p` to `q`.
* `evaluate_once` reads one task argument twice. Its function updates
  shared state. The deliberate second call in `evaluate_twice` changes
  `snapshot` on all four binary launch states.
* `store_first` and `read_first` start with `saved = t`. The function writes
  `saved = p` and returns `~p`. Explicit statement order determines whether
  `snapshot` captures `p` or `t`.

Two [additional probes](check_probes.py) stay outside both scores.
`order_probe()` passes `store(p)` and `saved` in the same argument list.
The checker accepts either explicit schedule per input. Icarus and the
reference Yosys lowering both matched `store_first` on binary inputs.
This observation supplies no portable ordering guarantee.
`return_probe()` uses `return a` in place of assigning the function result.
Icarus must match `actual_swap` on all 16 vectors. The reference Yosys
frontend rejected the return statement. A frontend accepting the syntax
also runs four SAT checks. Other failures fail the check.

## Frozen baseline

The frozen `svlens-105` executable had SHA-256
`0c9e71f78fec5b3884078cce6d230f11457bbd299a453452887a437376b7d2d1`.
Default and extended modes gave identical results. The graph and the
CDC alerts were scored separately against the `proc` labels.

| Group | View | TP | FN | FP | TN |
| --- | --- | ---: | ---: | ---: | ---: |
| Pure | Graph | 0 | 47 | 0 | 35 |
| Pure | CDC | 0 | 47 | 0 | 35 |
| Controls | Graph | 6 | 6 | 1 | 7 |
| Controls | CDC | 6 | 6 | 1 | 7 |

The extra pair in both views was `store_first` from `t` to `snapshot`.
The same receiver missed `p`. These targeted regressions measure structural
FF connectivity. They establish neither a physical timing violation nor
an estimate of the tool's accuracy on arbitrary designs.
