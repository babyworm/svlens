# Earlgrey PWM first-stage captures

The first synchronizer stage copies 536 configuration bits at a core clock
edge with both resets inactive. These span 32 multi-bit source registers
(511 bits) and 25 scalar registers, mapped into a 32-bit bank and six
84-bit banks. This is a digital connectivity label. It leaves asynchronous
bus coherence, data hold, metastability and physical timing unverified.

## Reproduction

Use [the benchmark checkout](../README.md), Python 3 and Yosys with Slang
(tested on Yosys 0.72+34). From the repository root run

```sh
python3 bench/opentitan/hold_pwm/prove_pwm.py build/earlgrey-pwm
python3 bench/opentitan/hold_pwm/test_pwm.py
```

The script checks [source hashes](sources.sha256) from lowRISC OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355` (Apache-2.0). Retain the
generated LICENSE with the reduced design. The extractor reads every
`prim_subreg` instance in `pwm_reg_top.sv`, its width and its `reg2hw`
binding. Only `regen` is local. The remaining fields feed `pwm_cdc.sv`
through `pwm.sv` and `pwm_core.sv`. The script replaces bus decoding
with arbitrary write ports and binds the generic two-flop implementation.
It uses no CDC report. The output `bits.csv` maps source Q to first-stage
Q by hierarchical endpoint and zero-based bit index.

## SAT check

The monitor predicts the next first-stage Q directly from the sending
FFs, using a separate least-significant-field-first layout. Starting from
arbitrary defined state, SAT checks equality after one simultaneous digital
step. Both clocks advance, so any write on the same step updates its
source after the sample. The arbitrary pre-edge Q values also cover a
stationary source. Both resets remain inactive. This check addresses one
capture and makes no assumption about subsequent edges or legal writes.

A second query requires a witness where all 536 receiver bits change from
zero to one together. The regression substitutes the slower second-stage
tap on the common bank and requires a counterexample. See `check.ys`,
`dut.sv` and `check.log` in the output directory.
