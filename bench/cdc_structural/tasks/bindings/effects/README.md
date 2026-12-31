# Function effects and task input snapshots

These examples check when a task or function reads its arguments and
which assignments affect later reads. The scored set contains 16 designs.
Seven controls have separate labels. Two calls with competing argument
effects have no pair labels.

## Reproduce

From the repository root, use Python 3.10+, Icarus Verilog and Yosys.
Omit `--sat` to run the four-state RTL simulations alone. Neither command
needs a svlens executable.

```sh
python3 -B bench/cdc_structural/tasks/bindings/effects/check_labels.py --sat
```

To compare a binary against these labels, run
`python3 -B bench/cdc_structural/tasks/bindings/actuals/compare.py build-release/svlens --effects`.
Add `--extended-checks` to repeat in extended mode. Use `--json` for
individual mismatches. The ordered cases and controls are scored separately.

The [generator](designs.py) emits self-contained RTL. The
[checker](check_labels.py) reuses the [actual argument fixtures](../actuals/check_labels.py).
Each scored design has two source FFs, `p` and `t` on `src_clk`, and two
receivers, `q` and `snapshot` on `dst_clk`. The four candidate pairs per
design include both present and absent paths. Reports on intermediate
variables such as `saved` and `first` are outside those four pairs.

```python
from bench.cdc_structural.tasks.bindings.effects.check_labels import cases, controls, order_probes

case = next(c for c in cases("effect_capture") if c.name == "captured_explicit")
print(case.rtl, case.values, case.pin_roles)
print([c.name for c in controls()])
print([(probe.name, probe.schedules) for probe in order_probes()])
```

## Deterministic cases

[labels.csv](labels.csv) gives the four-state receiver expressions and
the data paths. The 64 pairs include 34 active and 30 absent paths.
All three Yosys stages must match every role.

* **effect_capture** checks by-value copies and reads of shared state.
  In `captured_explicit`, the caller sets `saved = t` and calls
  `take_old(saved, p)`. The first formal holds the old value before the
  function writes `saved = p`. A live substitution would incorrectly
  change `q` from `t` to `p`.
* **effect_writes** samples a variable before and after a function writes
  it. A later blocking assignment cannot change an already scheduled
  nonblocking sample. Two calls to `exchange` return successive old values.
* **effect_calls** keeps effects inside discarded arguments and function
  wrappers. In `ignored_nested_call`, `pick` drops the return value of
  `stamp(p)`, but the write to `saved` still reaches `snapshot`.
  `independent_writes` uses two functions that update distinct variables.
  `task_twice_plain` checks the last scheduled write to both receivers.
* **effect_order** provides two explicit blocking schedules for each
  order probe. Every schedule has its own independent receiver labels.

Each row in [controls.csv](controls.csv) names a deterministic case in
its `contrast` column. Six changes model using a live wire, caching
an earlier call, moving a write, reversing calls, dropping an effect or
keeping the first scheduled assignment. The seventh uses
`first = exchange(first)`. Overwriting the argument before the function
samples it would give both receivers the same value. The checker requires each change
to alter the receiver vector exactly when `p` and `t` differ, including
X and Z. This gives 12 distinguishing vectors per control.

## Why the order probes are separate

In `nested_unsequenced`, the caller executes the following statements.

```systemverilog
saved = t;
receive(pick(saved, store(p)), t);
```

`pick` returns its first input. `store` updates `saved` to `p`.
The nested argument list both reads and writes `saved`. With `p=0` and
`t=1`, reading first gives `{q,snapshot}=10`. Writing first gives `00`.

In the reference run, Icarus 12.0 matched `nested_read_first` for RTL.
Icarus replay of Yosys 0.72+34 (`f91aacab1`) matched `nested_write_first`
after `proc -noopt`, `proc` and `proc; opt`. The second probe calls
`exchange(p)` and `exchange(t)` in the same argument list. All four models
matched `exchange_pt` on binary inputs. Those observations describe these
frontends only. The checker accepts either explicit schedule per binary
input, reports the matches by stage and keeps both probes out of scoring.

## Verification scope

The 16 scored cases and seven controls passed 368 Icarus RTL vectors,
92 Yosys SAT checks over binary launch states, and 276 binary netlist
replays. The reference netlists also agreed on all 792 input vectors
containing X or Z across the three stages. These checks establish sampled
values and pin roles for this corpus. They provide no timing guarantee.
