# Divider replay through a gated clock in a shared domain

The [12 fixed labels](expected.csv) test whether a divider and the clock
on the other side of a crossing can run independently. [The RTL](phase.sv)
uses a divide-by-two FF on either the source or destination side. The
opposite side uses zero, one or two low-phase latch gates. SGDC holds
both gate enables high.

The two roots have a 10 ns period and rising and falling edges at 0 and
5 ns. For each pair only the SGDC domain of `p` changes. Shared roots
must tick together, including through open gates. Independent roots can
pause under the free-clock model.

The first launch arms the sender. The payload can change only from the
second launch onward. FF1 loads only on its first active edge. Both
registers start at zero. Thus each shared-root design can load only zero.
Under independent clocks two launches can precede the first load.

| Divider side | Roots | First change (ns) | Only enabled load (ns) | FF1 |
| --- | --- | ---: | ---: | ---: |
| Destination | Shared | 23 | 13 | 0 |
| Source | Shared | 33 | 13 | 0 |
| Destination | Independent | 20 | 34 | 3 |
| Source | Independent | 30 | 46 | 3 |

## Reproduce

Run from the repository root with Python 3.10+. The oracle additionally
uses Yosys, SBY with ABC PDR, Icarus Verilog and vvp. Tool scoring and
the oracle can run independently.

```sh
b=bench/data_hold/divider_replay/phase
python3 -B -m unittest discover -s "$b" -v
python3 -B "$b/check_phase.py" --output build/phase --oracle
python3 -B "$b/check_phase.py" --output build/phase --svlens build-release/svlens
```

[The oracle](check_phase.py) runs 24 SAT covers and 12 unbounded
safety proofs. The formal model holds reset active and primary clocks
low for two steps, then releases reset. It constrains shared roots to
equal levels, leaves independent roots free and allows arbitrary data.
The 14-step covers require an actual load and a nonzero source in the
same history. Only the covers constrain the final sample. PDR proves
that FF1 always remains zero on the six shared-root designs.

Each check runs with two sampling orders. The `pre` model uses the
pre-edge data sampled by `clk2fflogic`. The `settled` model delays
formal observation of the divider by one step to read the updated parent
state. All labels agree across the two orders. [Icarus](replay.sv)
drives the real primary clocks in all 12 schedules, releases reset at
8 ns and supplies data 3. Table times refer to these simulations only.
Inspect `oracle/destination-1-shared/rtl.vcd` and the nearby
`pre/cover.vcd`, `settled/cover.vcd` and `proof.log` files.

## Compare binaries

Repeat `--svlens PATH` to check several builds. Each gets a numbered
folder containing `results.csv`, per-case SGDC, JSON and any tool VCDs.
The combined `summary.json` reports the following counts.

* `unsafe` counts shared-root cases incorrectly reported as violated.
* `miss` counts independent cases incorrectly reported as proven.
* `confirmed` and `excluded` count correct violations and proofs.
* `inconclusive` includes unresolved, conditional, skipped and missing
  results. `missing` separately counts absent endpoint pairs.

Add `--strict` to fail on any unsafe verdict, miss or missing pair, or
if any of the six independent controls lacks a verified violation.
Shared-root cases may remain unresolved. These are digital data-hold
checks under the stated clock and reset assumptions.
