# Divider reset release and extra clocks

A two-stage reset synchronizer delays the first rising divider edge until
**parent rise 3**. The next three occur on rises 5, 7 and 9. The
[eight cases](expected.csv) separate a missing edge order from a divider
that cannot run.

## Run

Use Python 3.10+ from the repository root. The independent oracle needs
Icarus Verilog, vvp, Yosys and SBY with ABC PDR. Tool scoring needs only
Python and the selected binary. Use fresh output subdirectories.

```sh
b=bench/data_hold/divider_replay/release
python3 -B -m unittest discover -s "$b" -v
python3 -B "$b/check_release.py" --output build/release --oracle
python3 -B "$b/check_release.py" --output build/release --svlens build-release/svlens --strict
```

The runner reads [clock_controls.sv](../../../../tests/cdc/hold/clock_controls.sv)
and writes each RTL and SGDC variant in the output directory. All cases
release external reset once and fix `mode=0`. The two-clock cases define
`TWO`, which ties source readiness high. The other cases set readiness
from `enable` on the falling edge of AUX. The crossing under test is
`clock_controls.payload` to `clock_controls.stage1`.

## Deriving the labels

On parent edge P1 only sync1 releases. On P2 the divider still sees
sync2 asserted. On P3 the released divider toggles for the first time.
Its configuration stays zero, so each later rise needs two more parent
edges. [Icarus](replay.sv) drives only primary pins, raises the payload
from 0 to 1 to 3, and checks both stages after every parent rise.

* `two`, `primary_high` and `release_high` independently test active-low
  resets, active-high primary reset and active-high local reset. FF1
  loads 1 at P3 and 3 at P5.
* `three` and `shared` differ only in the SGDC domain of AUX. Independent
  clocks may pause. The shared model requires identical levels of AUX
  and parent, with both starting low. An AUX fall before P1 is impossible
  there. The fall after P1 still arms a source edge before P2. Both cases
  load the same words. Rejecting one order cannot prove retention.
* `third` adds a two-bit count and loads FF1 when its old value is 2.
  A source change after P5 reaches FF1 on P7 and FF2 on P9.
* `never` and `never_high` hold sync1 at its asserted value. Payload
  reaches 3, while the divider and both receivers remain zero.

[The formal monitor](monitor.svh) holds reset for two global steps and
keeps all clocks low through release. Each 26-step SAT cover reaches P9
with payload 3. Both receivers must hold 3 in the six positive controls
and 0 in the two blocked controls. PDR checks divider phase through P9,
rules out early AUX fall on shared clocks, and proves both blocked
controls stay reset indefinitely. Output includes `rtl.vcd`, `cover.vcd`
and `proof.log` for each case. The labels concern digital release and
capture under these event constraints. They do not measure physical timing.

## Scoring

Repeat `--svlens PATH` to compare builds. Each gets `results.csv`, reports
and available VCDs. The combined `summary.json` counts independent
witnesses with valid metadata and parent pulses as `confirmed`. Checks
include both reset polarities, sync2 release at P2, the 3 then 2 parent
counts and the logical VCD destination pulses. A shared-clock violation
is reported separately as `shared` because those counts alone cannot
validate relative AUX timing. `unsafe` counts violations on blocked
controls, `miss` counts incorrect proofs and `inconclusive` includes
missing pairs. `--strict` requires all five independent positive controls
and rejects unsafe, missed, missing or invalid results. The shared case
and both blocked controls may remain unresolved.
