# Earlgrey boot transfer guards

[Three structural pairs](expected.csv) from pinned OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355` have two different proof
conditions. The extractor reads no svlens report. It checks the actual
clocks, asynchronous loads, reset values and connections before cutting
the combinational D cones. All inputs to each cut remain free except
for the named premises below.

## OTP Secret2 to keymgr

Require `u_otp_ctrl.rst_ni=1` and
`u_otp_ctrl.gen_partitions[5].gen_buffered.u_part_buf.state_raw_q=12'b100110101000`
(IdleSt) at each observed source edge. This is an extra mode condition.
[HW_CFG](../hold_otp_idle/README.md) is partition 2 and has a separate FSM.
IdleSt for HW_CFG does not supply this premise.

SAT proves that the eight-bit output gate and all 704 ECC buffer data
bits retain their arbitrary pre-edge values and that the buffer write
enable is zero. The extractor confirms a structural path from each
bank to the unreset keymgr state FFs. This proof concerns the senders.
The keymgr FFs can also load other data.

* `write.json` finds a write in InitDescrWaitSt.
* `lock.json` shows the gate changing in ErrorSt.
* `leave.json` shows a transition from IdleSt to CnstyReadSt. One idle
  sample cannot justify a longer interval.

## ROM comparison to power manager

Apply both active-low resets together before releasing either. Keep
them inactive thereafter. The ROM uses `rstmgr_aon_resets.rst_sys_n[1]`
and the power manager uses `u_pwrmgr_aon.rst_ni`. No case constraint on
the comparison, its result or the done signal is needed.

The power manager synchronizes done through two FFs and takes the
comparison result directly as the good payload. The [miter](miter.sv)
checks the following ordering at reset and inductively for independent
or coincident rising edges using pre-edge values.

```text
second done stage high implies first done stage high
first done stage high implies ROM checker Done
ROM checker Done implies comparator Done
```

In comparator Done the FSM stays there and `matches_q` retains its
value. When the second done stage is low, changing good alone cannot
change any of the five receiver D bits. The extractor checks that
good is the only power FSM input with a combinational route from
`matches_q`. The two copies share every other input and FF state.

* `checking.json` permits a changing result before completion.
* `open.json` confirms the receiver can distinguish good values when
  the second stage is high. The real sender is stable in this case.
* `stale.json` drops the reset-derived ordering. A high second stage
  can then coincide with a changing payload and a sensitive receiver.

These are digital local proofs and free-state controls. They do not
establish chip boot reachability, metastability tolerance or timing.
A later independent reset invalidates the ROM transfer argument.

## ROM control transitions

[ROM transition labels](rom_edges.csv) come from a complete SAT projection
of the joint six-bit checker state and its six-bit next value. The query
leaves the upstream controller, other FFs and external controls free on
each edge. It includes all 64 starting codes. Starting at the verified
reset code `111101`, six codes and 13 of the 71 pairs are reachable in
this projection. Each of the 58 unused codes can only stay put.

`min_edges_to_q` counts the shortest path to the old code in this graph.
For example, three edges suffice to reach Done in the projection. The
other FFs can take different free values at successive edges, so this
is a lower bound on the actual RTL boot latency. A row marked
`unreachable` cannot occur after reset under these control transitions.

`possible_first_d` lists all bits the first stage can sample if each of
the six state bits independently presents its pre-edge or post-edge
level. Only Checking to Done allows both values (`01`). Done to Done
forces high and all other pairs force low. Yosys projects the first
stage together with each transition and the runner cross-checks these
sets against every bit mismatch shared by both encodings.

The mixed-sample miter rechecks the induction above. It also requires a
stable result whenever the first stage samples high under that ordering.
The `unordered` control permits a changing result if ordering is absent.
Arbitrary digital sampling does not model analog glitches or timing.

## Smallest masks for a single source edge

The [mask labels](masks.csv) give the smallest subsets of a reference
encoding sufficient for sender retention. A dash leaves that bit free.
Bits are printed most significant first. Resets must be inactive.
Yosys enumerates the distinct state codes that can change the selected
output with all other inputs free, including unused state encodings.
The script rejects a partial enumeration. It exhaustively checks subsets
of the reference bits for a disagreement with every changing code, then
independently asks SAT to prove each minimum pattern sufficient.

For ROM the only code permitting a change is Checking, `10010`.
Fixing any one of `state_q[0]=1`, `state_q[1]=0` or `state_q[3]=1` to its
Done level excludes that code. The unmasked Checking witness rules out
a zero-bit solution. The mask must hold at every observed edge.
`before_check.json` leaves Waiting for Checking despite bit 1 initially
being zero. `unused_code.json` has bit 0 high without asserting done.
Use the separate ordering proof above for captures during boot.

The OTP labels separate the output gate, the data and the write enable.
A write can leave all data unchanged. The combined flag `otp_update`
is the OR of all three. Matching IdleSt on bit 4 alone excludes
every changing code for all three outputs. The other single-bit choices
cover only part of the transfer.

| Output protected | All sufficient one-bit choices matching IdleSt | Codes permitting a change or write |
| --- | --- | --- |
| Output gate | `[4]=0`, `[6]=0`, `[8]=1` | ErrorSt, IntegDigWaitSt |
| Data | `[4]=0`, `[9]=0` | InitWaitSt, InitDescrWaitSt |
| Write enable | `[4]=0`, `[9]=0` | InitWaitSt, InitDescrWaitSt |

`gate_only.json` permits a gate change under bit 9 low.
`write_only.json` permits a data change under bit 6 low.
`otp_leave.json` starts at IdleSt and `otp_unused.json` starts at the
unused code zero. Both satisfy the one-bit mask for this edge and can
enter ErrorSt, which violates it on the next edge. None of these free
starts establishes reachability during boot.

## Replay

Prepare the [pinned checkout and filelist](../README.md), Python 3.10+
and Yosys with Slang. Run from the repository root.

```sh
b=bench/opentitan/hold_boot_done
python3 -B "$b/test_boot.py" -v
python3 -B "$b/boot.py" --output build/boot-done
diff -u "$b/expected.csv" build/boot-done/results.csv
diff -u "$b/masks.csv" build/boot-done/masks.csv
diff -u "$b/rom_edges.csv" build/boot-done/rom_edges.csv
(cd build/boot-done && yosys -Q -s prove.ys && yosys -Q -s masks.ys && yosys -Q -s rom_edges.ys \
  && yosys -Q -s mixed.ys && yosys -Q -s rom_samples.ys)
```

The runner checks `sources.sha256` and elaborates the full RTL. Optional
`--net PATH` reuses a trusted flattened Slang JSON from the same checkout.
Verify its provenance separately. Preserve upstream licenses and
attribution with redistributed netlists.
