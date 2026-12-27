# Earlgrey OTP KDI response gap

During an interval free of both KDI responses, all 385 sender bits
retain their pre-edge values. The [mode](mode.sgdc) requires inactive
OTP reset, `scrmbl_valid_i=0` and `edn_ack_i=0` at the KDI boundary.
Keep those conditions throughout the interval. The test leaves payloads,
request inputs, counters and the current FSM state free. It checks
the actual FF update equations including all packed lanes.

| KDI register | Bits | Selected receiving registers | Input that can permit an update |
| --- | ---: | --- | --- |
| `key_out_q` | 128 | Flash address and data, SRAM main | `scrmbl_valid_i` |
| `nonce_out_q` | 256 | Flash random address and data, SRAM main | `edn_ack_i` |
| `seed_valid_q` | 1 | SRAM main | `scrmbl_valid_i` |

These seven directed cases came from an Earlgrey report. The SAT test
checks sender retention independently. It does not establish receiver
coverage, handshake safety during a transfer or timing at mode boundaries.
Neither OTP CSR write inactivity nor [HW_CFG idle](../hold_otp_idle/README.md)
implies a KDI response gap.

## Controls

* The primary proof checks all three write enables and the full Q-to-D
  equality when both responses are low. `active_valid.json` lifts only
  the first response restriction. `active_ack.json` lifts only the
  second. Each witness has an active Flash request and changes the
  indicated register group. WaveJSON reports control and change flags.
* A second proof checks a separate condition. With no Flash or SRAM
  requests, the set ResetSt, IdleSt and terminal ErrorSt is closed
  and all payloads hold. OTBN's request is tied low at this top.
  `prior_valid.json` and `prior_ack.json` omit the state premise. A
  pending operation can then change the payload at this edge. These
  free-state witnesses do not establish a reachable protocol sequence.
* The last proof checks retention at an IdleSt edge even with a
  request. `dispatch.json` shows the FSM can leave IdleSt at that
  edge, so a single sample of idle cannot justify a longer window.

## Replay

Prepare the [pinned Earlgrey checkout and filelist](../README.md)
at `ed044fc9760bdf9fc075d0015ba1db07fa075355` with Python 3.10+
and Yosys with Slang. Run from the repository root.

```sh
b=bench/opentitan/hold_kdi_idle
python3 -B "$b/test_kdi.py" -v
python3 -B "$b/kdi.py" --output build/kdi-idle
(cd build/kdi-idle && yosys -Q -s prove.ys)
```

The script verifies the reviewed inputs in `sources.sha256` and
elaborates the full design. Optional `--net PATH` uses an existing
flattened Slang JSON from the same checkout. Verify the file's provenance
separately. Preserve upstream licenses with shared netlists.
