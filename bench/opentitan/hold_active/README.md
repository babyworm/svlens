# Pinmux retention during active operation and sleep entry

This two-case dataset checks all four pinmux retention banks independently
of svlens. The inputs come from OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`.

| Case | Preconditions | Expected outcome |
| --- | --- | --- |
| Active edge | Reset inactive, sleep request low, arbitrary prior state | All 142 bits hold |
| Sleep entry | Reset inactive, prior state zero, sleep request rises | A witness changes all 142 bits |

Prepare the [pinned filelist](../README.md), put Yosys on PATH and run
from the repository root.

```bash
python3 -B bench/opentitan/hold_active/retention.py build/pinmux-retention
python3 -B -m unittest discover -s bench/opentitan/hold_active
```

The extractor verifies the [source hashes](sources.sha256) and copies
the sleep trigger, both write enables and the complete `p_sleep` block
from `pinmux.sv` lines 275–303, 356 and 392. The register package sets
the pad counts to 47 MIO and 24 DIO. Each pad has a data bit and an
output-enable bit. The wrapper leaves every D input and each pad's
software enable free.

[Yosys SAT](retention.ys) checks one active edge, then asks whether all
bits can change together on sleep entry. The second query must produce
a counterexample to `all_changed == 0`. A successful run writes `retention.sv`,
`retention.log` and the entry waveform `entry.json`. The test also checks
that tying the trigger high or low breaks the expected results.

This is a local write-enable check. The witness uses free D inputs.
It does not establish that the entire chip can drive those inputs
together. The [optional SGDC experiment](../cdc_audit/top-earlgrey-active.md)
separately measures which reported paths depend on this condition.
