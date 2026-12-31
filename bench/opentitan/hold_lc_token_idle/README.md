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

## Smaller inductive state

Two more SAT checks use the same extracted update equations and the same
write restrictions.

* The LC predicate `(fsm & 16'h8010) == 16'h8010` fixes bits 15 and 4.
  It admits 16,384 encodings, including the four states above and unused
  encodings. The checker leaves all 14 other bits free. The predicate
  closes under an LC edge and preserves an Off request.
* In the combined check, only bit 0 of the request and of each
  synchronizer stage must be high. That bit excludes On (`1010`) at
  StWait. The other three bits in each word are free. SAT proves that
  the LC predicate, these three bits and the Flash state bound all hold
  at their respective D inputs, and that the next ACK is Off (`0101`).
  ResetSt (`c07b`), the three Off loads and StIdle establish the base.
  Each condition depends on a single domain, so either clock can also
  stutter. This is a digital proof with no elapsed-edge requirement.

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

The run requires five proofs and 17 WaveJSON witnesses. Each interface
has four write witnesses, one command witness and a `*_dispatch.json`
trace. Releasing either write restriction can issue a command at IdleSt
and leave the projected state. The other controls exercise single edges
with different initial states.

* `msb_only.json` starts in CntIncrSt with bit 15 high and loses it.
  `low_only.json` starts in FlashRmaSt with bit 4 high and sets the request
  On. Neither LC bit suffices by itself.
* `prior_request.json` allows an uncleared LC request to enter a newly
  reset Flash pipeline. `prior_stage.json` leaves an On value in the
  second Flash stage even with LC reset values. It advances StWait to
  StEntropyReseed. `prior.json` starts in StRmaRsp and changes the
  acknowledgement from Off to On with the request inactive.

The traces expose only addresses, control signals and word change
flags. They omit token values. Full-chip reachability, physical timing,
actual mode entry and the safety of active transfers are outside these
proofs.

The script checks the files listed in `sources.sha256`. Optional
`--net PATH` reuses a trusted flattened Slang JSON from the same checkout.
Verify its provenance separately. Preserve upstream licenses with any
shared netlists.
