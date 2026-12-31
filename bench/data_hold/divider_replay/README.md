# Data-hold when a register drives the receiver clock

[These 16 circuits](expected.csv) test whether a proposed receiver edge
can follow an actual parent clock edge. A free input can create a
capture that the divider, reset or gate would prevent. Each case has a
`CUT` mutation replacing only the path from the divider Q to the clock
tree with an independent input. Any other use of Q stays wired to Q.

## Labels

The source starts at zero and updates with `payload | d`. Bits cannot
return to zero after reset release. A nonzero first receiver stage proves
a changed word was loaded. For a negative case proving FF1 always zero
excludes even the first load after a change. This is a deliberately
strong condition. It says nothing about analog stability or a system
failure.

| Label | Required reachable state | Safety property |
| --- | --- | --- |
| changed | FF1 and payload both reach 3 | A witness suffices |
| no_edge | Payload reaches 3 | No active leaf edge after reset |
| no_load | Payload reaches 3 and a leaf edge occurs | No enabled load |
| ordered | Payload reaches 3 and a load occurs in one history | FF1 always remains 0 |

Fourteen originals agree under both sampling orders. Five have a changed
capture. Of the nine negative controls, five block the edge, two block
the load and two allow both loading and source activity but require the
loads to come first. This last pair covers a separate source clock and
a source on the shared parent. Other controls vary the reset level, edge
polarity, divider Q fanout, opposite-edge enable, IO/4 counter and
low-phase gate condition.

The remaining two cases, `q_sample` and `q_sample_open`, are scored
separately. The parent updates both the divider and the load enable on
one edge. Reading the old enable and reading the new enable give
opposite answers. These two cases must not be included in a single
false-alarm rate.

## Independent checks

Run from the repository root. Only Python 3.10+ is needed to emit RTL,
SGDC and to test label handling. The full check uses Yosys, SBY with
ABC PDR, Icarus Verilog and vvp.

```sh
b=bench/data_hold/divider_replay
python3 -B "$b/circuits.py" --output build/divider-rtl
python3 -B -m unittest discover -s "$b" -v
python3 -B "$b/verify.py" --output build/divider-oracle
```

[The verifier](verify.py) runs without a CDC report. It applies the
active-low reset for two formal steps with primary clocks low. Reset
then stays released. Primary clock levels and data are free, subject to
the two per-case mode restrictions in the generated SGDC. In
`case_enable` the enable stays low. In `case_reset` only the generator
remains in reset.

* `pre` uses Yosys `clk2fflogic`, which reads data from just before
  the generated edge.
* `settled` delays the observation of the leaf by one formal step. The
  same lowering then reads the parent registers after their update.
  This models the ordering of the nonblocking assignments in these
  circuits. It adds no divider stage to the DUT.
* `cut` checks the mutated circuit with settled sampling. All 16 cuts
  can load changed data.

The checker verifies 48 reachability queries at 14 formal steps, one
per circuit and configuration. It verifies 20 unbounded safety proofs
using PDR. No cover condition constrains a proof. [Icarus](replay.sv)
separately exercises the 16 actual and 16 mutated RTL designs with
noncoincident active input edges. The simulation schedule is one
example under the free-clock model. The formal steps do not represent
elapsed time. Inspect the generated `cover.vcd`, `safety.log` where
applicable, and `rtl.vcd` and `vvp.log` for the two simulation runs.

## Compare svlens

```sh
python3 -B "$b/score_divider.py" --svlens build-release/svlens \
  --output build/divider-check --require-driver
```

[The scorer](score_divider.py) checks the specific
`payload -> stage1` Ac_cdc04 row, both declarations and all RTL write
sites. On an internal-clock stop it checks the sampling FF, clock pin,
event, effective divider edge, driver register, parent pin and event,
and folded gate count. Omit `--require-driver` when comparing builds
that predate driver metadata. The scorer keeps missing rows, skipped
checks, conditional results and unresolved checks separate. A
`replayed` result also checks the driver, reset and polarity in the
witness. The two autonomous positive controls must reach the capture
on their first parent event. See the [phase controls](phase/README.md)
for the paired SGDC runs with and without a shared clock domain.
The [reset release cases](release/README.md) check both polarities,
auxiliary clocks and the first three generated edges after a two-FF release.

In `results.csv`, `grade` evaluates the original circuit. The
`if_reused` column records what would go wrong if the verdict for
the altered clock were copied back to the original. A changed capture
on the cut is valid on that cut. It is never evidence that the
unmodified divider could produce the same edge.
