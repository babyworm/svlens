# Earlgrey clock hints during reset release

The [four lanes](cases.csv) connect the AES, HMAC, KMAC and OTBN idle
ports to the clock manager status FFs in [pinned OpenTitan](../README.md)
at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. This is a reference for
the idle port to CSR path. It makes no inference about each producer's
internal state or whether the complete SoC permits a given edge order.

## Window and counterexample

The extractor checks 16 hint and status FFs, two gate FFs, the port aliases, the asynchronous
loads and the clock pins. In `u_clkmgr_aon`, asserting `rst_ni` low sets
the CSR hint and status bits to one. Asserting `rst_main_ni` low clears
both synchronizer stages. Start with both resets effective, release
them and keep them inactive with `u_reg.reg_we=0`. Count completed
rising edges of `clk_main_i` since release. The CSR clock `clk_i` can
advance independently.

| Main edges completed before the CSR sample | Stage 1 | Stage 2 | Status D |
| --- | --- | --- | --- |
| 0 | 0 | 0 | Inverted idle |
| 1 | 1 | 0 | Inverted idle |
| 2 or more | 1 | 1 | 1 |

Yosys SAT checks the update equations in [miter.sv](miter.sv) against
the extracted D inputs for every FF state. With writes off, the hint
retains its value. Each main edge shifts the hint one stage. Status D
equals the second stage OR inverted idle. These facts also hold across
intervening CSR edges. If the two clocks rise together, the CSR samples
the pre-edge second stage. A simultaneous second main edge is too early.

* `early_0.json` and `early_1.json` show idle high driving all four
  status bits from one to zero. No software write is required.
* `late.json` shows the next CSR edge after both main edges. Idle is
  still high. Status D is one, so an earlier zero in Q can change.
  After this CSR sample Q stays one under the stated conditions.
* `write.json` drops the write restriction. Address 0x10 permits all
  four hints to be cleared. A new main reset also clears both stages
  and restarts the window.

The benchmark treats the idle ports as arbitrary digital inputs.
Actual reset sequencing, edge availability, metastability, setup and
hold timing require separate checks. A static no-write constraint alone
does not establish that two main edges have elapsed.

## Independent evidence from the main gate

The [four sender paths](senders.csv) start at the second synchronizer
stages. Each `clk_main_*_hint` wire aliases that stage's Q. Forcing
these wires would assume the result. Instead, observe
`u_clkmgr_aon.u_main_cg.en_o=1` under the reset and write history above.
The extractor checks that `u_pwrmgr_aon.rst_ni` aliases
`u_clkmgr_aon.rst_main_ni` and that the gate enable comes from two
zero-reset FFs with the same main clock and reset as the hint stages.
Both resets must have overlapped before either was released.

Yosys checks the reset state and induction step with arbitrary gate
requests and idle inputs. A high gate stage implies all first-stage
hints are high. A high second gate stage also implies all second-stage
hints are high. A CSR edge leaves the programmed hints unchanged,
so the induction covers independent or coincident clock edges. With
the gate enabled, all four sender Q and D bits and status D bits are
one. Status Q can still change at the next CSR sample (`late.json`).

`early_1.json` shows why a high enable request or first stage is
insufficient. `no_history.json` drops the reset history and shows a
sender changing despite a high gate and no current write. This arbitrary
state is excluded by the induction. A new reset restarts the proof.

## Replay

Prepare the checkout and filelist, Python 3.10+ and Yosys with Slang.
Run from the repository root.

```sh
b=bench/opentitan/hold_clock_hints
python3 -B "$b/test_hints.py" -v
python3 -B "$b/hints.py" --output build/clock-hints
diff -u "$b/cases.csv" build/clock-hints/results.csv
diff -u "$b/senders.csv" build/clock-hints/senders.csv
(cd build/clock-hints && yosys -Q -s prove.ys)
```

The script verifies the reviewed files in `sources.sha256`. It elaborates
the full filelist by default. Optional `--net PATH` uses a trusted flattened
Slang JSON from that checkout. Check its provenance separately. Retain
upstream licenses with shared netlists.
