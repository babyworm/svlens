# Task bindings across Yosys lowering stages

These 35 SystemVerilog designs exercise repeated expressions, aliases,
lane writes and wildcard priority. Launch FFs `p` and `t` use `src_clk`.
An automatic task on `dst_clk` writes `q` and sometimes `snapshot`.
The 51 receivers give 102 candidate pairs. A separate undriven control
checks that an invalid input stays out of the scored population.

## Run and import

From the repository root, use Python 3.10+, Icarus Verilog and Yosys.
The reference run used Icarus 12.0 and Yosys 0.72+34 (`f91aacab1`).
The commands use temporary files and require no svlens binary. Omit
`--sat` for the four-state RTL checks alone.

```sh
python3 -B bench/cdc_structural/tasks/bindings/boundaries/check_labels.py --sat
```

The [generator](check_labels.py) uses the [parent task wrapper](../check_labels.py).
Importing cases requires only Python. Each `case.rtl` is a complete design.

```python
from bench.cdc_structural.tasks.bindings.boundaries.check_labels import cases, undriven

for case in cases("lanes"):
    print(case.name, case.roles, case.pin_roles)
    print(case.stage_roles["noopt"], case.stage_roles["opt"])

print(undriven().rtl)
```

## Choose the reference for the question

[labels.csv](labels.csv) gives the expected four-state receiver expressions
and settled binary roles. [stages.csv](stages.csv) specifies every
source and receiver whose role differs at any structural stage. All other
pairs retain their settled roles. Each stage starts from the same elaborated
design. The [pin checker](check_stages.py) rejects a role mismatch even
when the number of active pairs stays the same.

| Reference | Data | Control | Both | Absent |
| --- | ---: | ---: | ---: | ---: |
| Settled binary `case.roles` | 48 | 13 | 0 | 41 |
| `proc -noopt` | 44 | 22 | 4 | 32 |
| `proc` or `case.pin_roles` | 44 | 19 | 4 | 35 |
| `proc; opt` | 47 | 14 | 0 | 41 |

Use `case.sources` for binary sensitivity and `case.pin_roles` for a
structural comparison against `proc`. A path through a mux select or
synchronous reset counts as control. A source can reach both a selector
and a data pin. In a vector mux the check follows only the corresponding
bit of each word. The pin labels describe the specified Yosys stages.
Other implementations may share gates or remove redundant logic.
Physical glitch and sampling risk require timing and protocol evidence.

## What the cases distinguish

* **aliases** covers a ternary with two identical actuals, an input
  overwritten after an earlier sample, and two copies of the same packed
  argument. In `alias_lane` changing one formal leaves the other intact.
* **repeated** compares duplicate inversions, duplicate XORs and binary
  identity. In `repeated_xor`, `t` reaches data and select at `proc`,
  then reaches only data after `opt`. In `binary_identity`, `p` and
  `p ^ 0` agree on binary inputs. At `p=Z`, the true arm yields Z and
  the false arm yields X. The selector survives only at `proc -noopt`.
* **calls** moves the repeated inversion or XOR between a function called
  inside the task and a function result passed as a task argument.
* **lanes** checks ascending indices, overlapping slices, conditional
  writes and Z propagation. `partial_default` and `whole_default` agree
  on every RTL vector. On `snapshot`, the former keeps a data path from
  `t`. The latter has both roles at `proc` and only control after `opt`.
  The high lane's `p` never drives that low receiver. In `xor_lane`
  the Z-to-X conversion occurs when `t=1`.
* **slices** moves a three-bit window in either direction, then reads
  its newly assigned bits. `splice` reads across a boundary between
  two assignments. `parts` starts without a whole-word default and
  overwrites the middle two bits. Each pair swaps declaration direction
  while keeping the same bit offsets from the right end.
* **selectors** tests complementary conditions, `case`, `casez` and
  overlapping wildcard patterns. For `t=Z`, `binary_case` takes the
  default and `binary_casez` matches the first arm. Neither condition
  writes the automatic local in `complementary_if`, so it reads X.
  Swapping the overlapping patterns changes the winner at `p=t=1`
  and adds a control path from `p`.
* **case_keys** compares a signal in a case item with a signal in the
  selector. A Z item acts as a wildcard in `casez_key`. The two keys
  of `case_multi` cover opposite binary values. Moving the wildcard
  between the two bits swaps the control input. Removing it requires
  both controls.

## Verification scope

The [shared replay](../../bounded/check_labels.py) checks 560 RTL inputs
over 0, 1, X and Z, then derives binary sensitivity by toggling one launch
at a time. Yosys SAT verifies 140 original binary states and 240 probes
that fix selector reads while leaving all data reads free to follow the
launch FFs. All 420 binary simulations of the three generated netlists
agree with RTL. Each stage also sees 420 input vectors containing X or Z.
The checker reports receiver differences separately. The reference counts
are 88, 90 and 92 respectively. A binary proof cannot establish four-state
equivalence.

`undriven()` reads `v[1]` after writing only `v[0]`. Icarus must observe
X on `q` and the correct low bit on `snapshot` for all 16 input vectors.
Yosys `check -assert` must specifically flag the undriven high lane.
This control contributes no positive or negative CDC pairs.

The [arrival-order check](arrivals/README.md) separates binary pulses,
unknown values and overlapping selects on the same receiver.
