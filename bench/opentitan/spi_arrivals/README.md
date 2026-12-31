# Arrival order in SPI event logic

A launch FF can have no effect on settled D and still matter during
a transition. The [checker](check_arrivals.py) tests this possibility
for all 26 [OpenTitan SPI host pairs](../spi_fsm/README.md) with a
structural path and no settled binary influence. It also covers all 15
such pairs in the [reduced FSMs](../../cdc_structural/routes/fsm_influence/README.md).

| Cases | Inert pairs | Different intermediate D | Same result with an isolated FF update |
| --- | ---: | ---: | ---: |
| SPI host RTL | 26 | 8 | 3 |
| Reduced logic | 15 | 12 | Outside the free snapshot model |

## Replay

Use Python 3.10+, Yosys with Slang and OpenTitan checkout
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. From the repository root run

```sh
python3 -B bench/opentitan/spi_arrivals/check_arrivals.py --checkout bench/opentitan/.ot-src
```

The checker verifies [the original source digests](../spi_fsm/sources.sha256).
It uses the existing register inventory and Yosys pin extraction without
invoking svlens. [labels.csv](labels.csv) lists the complete set of
split sites with witnesses for each pair. The space-separated names are
alternatives. An empty field means that no site worked under this model.

## Boolean experiment

Keep all inputs and other FFs fixed. Change one source Q bit with reset
released. Evaluate two settled copies and two intermediate copies.

* Early uses the old Q vector with one named combinational bit carrying
  its new value.
* Late uses the new Q vector with that same bit carrying its old value.

All consumers of the chosen bit see the same substitution. Other logic
settles around it. Yosys SAT checks every distinct named combinational
output bit after process lowering, 122 in the SPI host and five per
reduction. Aliases share a site. For every marked site both orders must
produce a counterexample, possibly with different inputs. A separate
query rejects any unlisted site, a settled D change or an undefined
comparison. This model excludes simultaneous changes of multiple source
bits and skew within unnamed cells.

All eight original witnesses involve `lead_cntr_q` and `state_changing`.
With `step_early=1`, the new FF vector also equals the old D vector
for **all 26 registers**. Only `bit_cntr_q`, `byte_starting_cpha1` and
`sample_en_q` have an early witness under that condition. No late
witness meets it. This additional condition applies only to the SPI host.

## A single counter transition

The checker also uses the original sequential FSM. Release reset after
step 1. Set `en_i` high and issue one valid command at step 2 with
`csnlead=4` and all other fields zero. All other control inputs stay
low. At steps 6 and 7, all FFs are zero except `spi_host_st_q=WaitLead`,
`csnlead_q=4` and the lead count changing from one to zero.

| Observation | Next state seen by the decoder | `state_changing` | D of both `byte_starting_cpha1` and `sample_en_q` |
| --- | --- | ---: | ---: |
| Before | WaitLead | 0 | 0 |
| Change flag first | WaitLead | 1 | 1 |
| State decode first | InternalClkHigh | 0 | 0 |
| After | InternalClkHigh | 1 | 0 |

The middle rows are two alternative orders. The checker proves the
complete snapshots on the uncut FSM and the D values on the four copies.
See `hw/ip/spi_host/rtl/spi_host_fsm.sv` lines 193–198, 294–315 and
421–435.

The reduced cases share combinational logic across clock placements.
Each pair is counted once. Some witnesses involve only the change flag.
Others split the two bits of the decoded state. The priority guard
blocks all three inert pairs even with this substitution.

These results describe a Boolean delay model for a local transition.
They establish neither a physical glitch or its capture nor full-system
boot reachability. Absence of a witness gives no timing or CDC waiver.
