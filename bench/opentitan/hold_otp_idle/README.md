# Earlgrey HW_CFG stability at an idle edge

The two storage banks in `u_otp_ctrl.gen_partitions[2].gen_buffered.u_part_buf`
hold all 1,928 bits at a rising edge when `rst_ni=1` and the current
`state_raw_q=12'b100110101000` (IdleSt). Yosys SAT checks every possible
pre-edge value of the banks and proves `buffer_reg_en=0` separately.

The [seven expected results](expected.csv) cover three universal properties
and four existence checks. State encodings are 12-bit binary strings.

| Current state | Reset level | Required witness |
| --- | --- | --- |
| InitWaitSt | 1 | Write enabled and at least one data bit changes |
| ErrorSt | 1 | At least one output gate bit changes |
| IdleSt | 0 | Both banks change on reset |
| IdleSt | 1 | The FSM can enter CnstyReadSt while both banks hold |

The last witness rules out treating IdleSt as an invariant. A longer hold
requires IdleSt at each relevant source edge and reset inactive throughout
the interval. The checks leave the other state bits and local input pins
free. They do not establish reachability from power-up, physical timing
or stability during reset transitions.

## Reproduction

Use OpenTitan `earlgrey_silver_release_v5` at
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Prepare the
[pinned Earlgrey filelist](../README.md) and put Yosys with its Slang plugin
on PATH. Run from the repository root.

```bash
python3 -B bench/opentitan/hold_otp_idle/otp_idle.py --output build/otp-idle
python3 -B -m unittest discover -s bench/opentitan/hold_otp_idle
```

The [extractor](otp_idle.py) verifies the [input hashes](sources.sha256),
flattens the full design and checks the shared clock, reset polarity and
wiring of the state FF, the 8-bit output gate and thirty 64-bit data FFs.
It also checks that the ECC register write enable is driven by
`buffer_reg_en`. The [miter](miter.sv) uses the extracted D and asynchronous
load values. Only the current state and reset level are constrained in
the three proofs. The model exposes every other input independently of
svlens and allows arbitrary values for RTL don't-care bits.

The output directory contains `otp_idle.csv`, the extracted `dut.json`,
`miter.sv`, the Yosys script and log, and four WaveJSON witnesses with the
current and next data values. Run `yosys -s prove.ys` in that directory to
repeat the SAT checks without elaborating the full design.
