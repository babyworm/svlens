# CDC register path cases

These original tests check the roles and bits that cross from `src_clk`
to an unrelated `dst_clk`. They check digital connectivity and the stated
structural policy. They do not establish physical metastability or timing.
Run `python3 tests/test_cdc_routes.py build-release/svlens -v` from the repository
root to check the CLI. The labels are fixed before the implementation changes.

## Fixed bypass pins

In [bypass.sv](bypass.sv), the two instances have opposite one-bit straps.
[bypass.csv](bypass.csv) identifies each launch, first destination and second
capture. Run `python3 check_bypass.py` here with Yosys on PATH. It independently
checks clock pins, second-stage inputs, D connections and selector inputs
after elaboration, flattening and constant folding.

Score each named launch/first pair once. The absent pairs check that dead inputs
are missing from the graph. The live roles have the following policy.

| Role | Expected behavior |
|---|---|
| copy | The first FF samples the launch FF directly. Its only reader is the second FF. No warning. |
| control | An asynchronous bit selects a value before capture. Copying the result does not synchronize the selector. Report Ac_cdc01. |
| logic | Combinational data feeds a two-stage chain. Flag the possible glitch with Ac_cdc02. |

## Repeated bits and first-stage taps

[wide.sv](wide.sv) repeats a source bit across a bus. The low bit comes
from either that source or a separate tag. A single second FF copies one
end, and a debug port can expose the opposite end. The intermediate rows
exercise composition through aliases. [wide.csv](wide.csv) lists the eight
configurations. Run `python3 check_wide.py` with Yosys on PATH. It checks
the D, Q, clock and debug pins before unused bits are optimized away.

The 48 labels cover two launch FFs at each of 4,033, 4,097 and 4,161 bits
for every configuration. Score each launch separately. Unused first-stage
copies do not count as additional synchronizers.

| Role | Expected behavior |
|---|---|
| absent | No first-stage D bit reads this launch. Expect no edge. |
| raw | The second FF copies a different launch. Report Ac_cdc01. |
| tap | The launch reaches both the second FF and an exposed first-stage Q. Report Ac_cdc05. |
| copy | The second FF reads this launch and no debug output taps it. No warning. |

The regression also checks a separate case where multiple first-stage
positions for one source bit reach second-stage FFs. Count distinct
first-stage positions for Ac_cdc03 even if the path view groups them.
