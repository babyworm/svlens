# Earlgrey lifecycle CSR idle

Two hold checks start at `u_lc_ctrl.transition_token_q`, with receivers
in Flash and KMAC. A third starts at `u_flash_ctrl.u_flash_hw_if.rma_ack_q`
and ends at the first LC synchronizer stage. The [mode](mode.sgdc)
constrains the two LC CSR write ports. It leaves both senders free.

## Different startup requirements

* **LC token.** At any LC edge with reset inactive, no SW write and no
  TAP write, all 128 bits retain their previous value. The proof checks
  both real CSR decoders and the command output. The mutex owner and
  all token bits are arbitrary. One edge is sufficient for this result.
* **Flash RMA acknowledgement.** Assert LC and Flash resets together,
  then keep both write ports inactive from first release onward. The
  request and acknowledgement stay Off. An earlier RMA operation
  invalidates the inference from present CSR inactivity alone.

The extractor follows the physical reset and clock aliases and checks
each asynchronous load. The LC reset shares a net with OTP at this top.
The two domains can advance independently. Induction uses these steps.

1. No write at either LC register interface implies no transition command.
   From ResetSt, IdleSt, EscalateSt or InvalidSt with the RMA request Off,
   the next LC state remains in this set and the request stays Off.
2. With that request Off, both Flash synchronizer stages preserve their
   reset value Off. Flash states StIdle through StWait remain in that
   set and the next acknowledgement equals Off. These are inductive
   hypotheses established from reset. The SGDC does not clamp any of
   these registers.

## Replay and controls

Prepare the [pinned OpenTitan checkout and filelist](../README.md)
at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. With Python 3.10+
and Yosys with Slang, run from the repository root.

```sh
b=bench/opentitan/hold_lc_token_idle
python3 -B "$b/test_token.py" -v
python3 -B "$b/token_idle.py" --output build/lc-token-idle
(cd build/lc-token-idle && yosys -Q -s prove.ys)
```

Each interface has four write witnesses and one command witness. The
WaveJSON files report addresses, control signals and word change flags.
They omit token values. `prior.json` permits a pre-existing Flash response
state. It shows that the acknowledgement can change from Off to On with an
inactive request and no CSR writes. These controls exercise local RTL
conditions. Full-chip reachability, physical timing, actual mode entry
and the safety of active transfers are outside these proofs.

The script checks the files listed in `sources.sha256`. Optional
`--net PATH` reuses a trusted flattened Slang JSON from the same checkout.
Verify its provenance separately. Preserve upstream licenses with any
shared netlists.
