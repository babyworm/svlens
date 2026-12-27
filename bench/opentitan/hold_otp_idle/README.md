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
can be checked with a weaker condition at each relevant source edge,
with reset inactive throughout the interval. The checks leave the other
state bits and local input pins free. They do not establish reachability from power-up, physical timing
or stability during reset transitions.

## Smallest common condition for one edge

With reset inactive, `state_raw_q[4]=0` suffices to hold all 1,928 bits
and keep the write enable low. The [mask](masks.csv) lists the fixed
IdleSt bit, MSB first. Dashes leave bits free. This does not imply IdleSt.

The script projects every possible gate change, data change or enabled
write onto the full 12-bit state. It includes unused encodings and rejects
partial enumerations. Of the subsets of IdleSt bits, only bit 4 by itself
excludes all four possible update codes. A separate SAT proof checks this
one-bit condition. The existing controls prevent weaker interpretations.

* In `lock.json`, bit 9 is low while the gate changes.
* In `write.json`, bit 6 is low while data changes.
* In `reset.json`, bit 4 is low while reset changes both banks.

Run `yosys -s project.ys` and `yosys -s masks.ys` in the output directory
to replay the enumeration and sufficiency proof.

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
