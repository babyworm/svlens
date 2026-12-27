# Earlgrey hardware debug during lifecycle initialization

The hardware debug sender retains `Off` (0101) from reset while
`lc_state_raw_q[144]` stays high at every source edge. This is one
conditional proof for a four-bit sender shared by multiple receivers.
It covers neither receiver timing nor metastability.

## Reproduce

Prepare the [Earlgrey filelist](../README.md) at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355` and put Yosys with Slang
on PATH. From the repository root run

```bash
b=bench/opentitan/hold_lc_prod
python3 -B "$b/lc_prod.py" build/lc-prod
python3 -B -m unittest discover -s "$b"
(cd build/lc-prod && yosys -m slang -Q -s lc.ys)
```

The [script](lc_prod.py) checks [source hashes](sources.sha256), elaborates
the actual `lc_ctrl_fsm` with its sender and decoder, then runs Yosys SAT
without reading svlens output. It writes `lc.ys`, `lc.log` and four VCDs.
`observed.csv` records the final state bit and debug output from each
waveform for comparison with [expected.csv](expected.csv).

## Proof and controls

Three independent checks establish the reset base and induction steps.

1. Asserting `rst_ni` low sets bit 144 high and the sender to `Off`.
2. With reset released, a high bit 144 forces the next sender value
   to `Off`. The prior sender and other state bits remain free.
3. With reset released, a high bit 144 at both the state register and
   the OTP input `lc_state_i` preserves this bit on the next edge.

Four five-step controls use reset at step 1, an initialization request,
valid lifecycle data, `LcIdBlank`, `LcCnt1`, no transition command and
no escalation. At step 5 each proof checks the loaded state, absence
of a state error and expected debug value. `LcStProdEnd` and `LcStProd`
give `Off`. `LcStDev` and `LcStRma` give `On` (1010). Two additional
`-falsify` queries must produce counterexamples to `Off` for those enabled
states. These controls exercise the FSM interface. They leave the actual
OTP programming and full-chip startup sequence outside the proof.

## Conditional svlens profile

[prod-end.sgdc](prod-end.sgdc) assumes one internal lifecycle state bit
from reset release onward. It leaves the debug sender unconstrained.
In `lc_ctrl_state_pkg.sv`, bit 144 is the low bit of word 9.
`LcStScrap` (the reset state) and `LcStProdEnd` use B9, whose low bit is
one. Every debug-enabled encoding in `lc_ctrl_signal_decode.sv` uses A9,
whose low bit is zero. `LcStProd` also uses A9, so the profile excludes
ordinary production even though that mode disables debug too.

`top_earlgrey.sv` connects the sender's controller to
`clk_io_div4_timers` and `rst_lc_io_div4_n[Domain0Sel]`, with
`Domain0Sel = 1`. Run the profile separately from other modes.

```bash
rc=0
build-release/svlens cdc --single-unit --top top_earlgrey \
    -F bench/opentitan/filelists/top_earlgrey.f --format json -q \
    -o build/lc-prod/report \
    --declare bench/opentitan/cdc_audit/top-earlgrey-declarations.yaml \
    --sgdc bench/opentitan/hold_lc_prod/prod-end.sgdc || rc=$?
test "$rc" -eq 254
```
