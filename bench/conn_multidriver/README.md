# Packed wire driver overlap

[packed.sv](packed.sv) contains 19 original eight-bit wires. Twelve have competing drivers and seven are controls. The pattern of binding a child output to an indexed interrupt wire also appears in the [OpenTitan timer testbench](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/rv_timer/dv/tb/tb.sv#L19-L39). We injected the conflicts in this fixture. The example in OpenTitan has a single driver.

[labels.json](labels.json) maps each wire to the inclusive low and high offsets of its conflicting bits, or null for a control. Offset zero starts at the right bound of every packed dimension. For example, `desc[1]` covers offsets 4 through 7 while `asc[1]` covers 0 through 3. Packed struct fields use the same flattened offsets. In `aliases`, the two names in an untagged packed union both select the upper four bits. In `independent`, the union and the adjacent field stay separate.

Run `python3 check_oracle.py` here with Icarus Verilog and `vvp` on PATH. The testbench checks all 512 binary combinations of `sel`, `a` and `b` independently of svlens. The clock input is unused. Each of the 35 conflicting bits resolves to X for exactly 256 combinations where two independent bits disagree. The other 117 bits are always binary. All bits must take both 0 and 1. This test relies on known inputs and distinct data sources. Drivers that always agree cannot be distinguished this way.

The controls include nonoverlapping slices, fields and generated instances. In `partial_clean` a second driver fills the high-impedance half left by a child. In `switched` the two children enable complementary lanes. The checker reports only definite overlaps. An unknown selector alone does not establish a conflict.

Run `svlens conn packed.sv --top top --format json -o out`. The regression in `tests/test_conn_drivers.py` compares `MULTIPLE_DRIVERS`, `driver_overlap` and the two source sites against this fixture for both `conn` and `all`. It also checks that disabling driver analysis suppresses the findings.
