# SPI transition events with reconverging controls

[fsm.sv](fsm.sv) reduces the `WaitLead` and `WaitTrail` transitions
in the [OpenTitan SPI host example](../../../opentitan/spi_fsm/README.md).
It retains a higher-priority override, an enable, a default assignment
followed by a case statement, and a stall gate on the event capture.
The two-bit state and counters are free snapshots. This model omits the
command protocol and the sequential history of the original counters.

[labels.csv](labels.csv) rates each launch FF at the D input of
`event_q`. The three possible labels are as follows.

| Label | Combinational path | Can a change of this Q vector alone change settled D? |
| --- | --- | --- |
| live | yes | yes |
| inert | yes | no |
| absent | no | no |

The `start` event detects entry to `WaitLead`. A lead counter expiry
changes the state from `WaitLead` to `High`. Staying in `WaitLead`
fails the change test, while leaving it fails the entry test. The same
counter affects `high` and `level`, which respectively detect entry
to `High` and the decoded `WaitLead` level. Other variants exercise
entry to `Idle` or either target, a priority override, an alternative
transition target and default, and removal of one counter condition.
In `guarded`, a separate event guard blocks the lead-dependent override.
In `released`, removing that guard makes the same counter live.

## Independent replay

Run the [checker](check_fsm.py) with Python 3.10+ and Yosys on PATH.
The optional second command counts svlens edges and rule categories
by launch clock and label.

```sh
check=bench/cdc_structural/routes/fsm_influence/check_fsm.py
python3 -B "$check"
python3 -B "$check" --svlens build-release/svlens
```

`cases()` yields the case name, standalone RTL and a map from source
name to `(launch_clock, structural, functional)`. The receiver always
uses `dst_clk`. The suffixes `sync`, `lead`, `trail` and `both` put
neither, one or both counters on an unrelated `src_clk`.
Yosys checks FF pins and logic paths, then evaluates all 512 binary
snapshots per design. The 48 circuits have 288 directed pairs. Among
the 48 asynchronous pairs, 16 are live, 28 inert and four absent.

## Different arrival times

An inert label supplies no CDC waiver. In `start_lead` the checker
holds the state in `WaitLead`, enables the FSM, clears override and
stall, and changes `lead_q` from one to zero. Both settled values
give zero at D. If the change detector sees the new state before
the entry decoder does, D becomes one. The reverse order gives zero.
The same four evaluations in `priority_lead` all give zero.

This test forces an intermediate Boolean value to exercise one possible
arrival order. It neither models physical delays nor proves the presence
or absence of a sampled glitch, metastability or a reachable transaction.
