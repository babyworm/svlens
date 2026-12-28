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
