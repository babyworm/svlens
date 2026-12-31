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

## Independent receiver inventory

[The receiver extractor](receivers.py) starts at the Q pins of all 385
response bits in the flattened design. It walks forward through buffers
and muxes to the first FF on each path. It follows each data arm by lane
and records paths through a selector or FF enable separately. Banked muxes
share selectors. Bitwise muxes have one selector per lane. Unknown cell
types on a reached path and ambiguous drivers stop the extraction.

The [ten directed pairs](receivers.csv) come from the pinned netlist.
The algorithm supplies no destination list and reads an optional svlens
report only after writing the inventory. The pins checked by the test
include the following clock relationships.

| Receiver clock | Register pairs | Distinct data lane edges | Selector or enable edges |
| --- | ---: | ---: | ---: |
| Main root, Flash and main SRAM | 7 | 769 | 0 |
| Gated I/O divide-by-four, retention SRAM | 3 | 257 | 0 |

The retention clock gate takes the KDI clock as its input. Count those
three separately when measuring crossings between independent clocks.
All ten pairs map identical lane offsets. Only bits 0 through 127 of
`nonce_out_q` reach these receivers. Lane numbers are zero-based in
Yosys bit order. A structural path may be disabled by control logic.
These counts alone do not establish a hold result or an RTL defect.

```sh
b=bench/opentitan/hold_kdi_idle
out=build/kdi-receivers
python3 -B "$b/receivers.py" --output "$out"
diff -u "$b/receivers.csv" "$out/pairs.csv"
python3 -B "$b/test_receivers.py" -v
```

The script checks both hash manifests. As with the sender test, an
optional `--net` must come from the same trusted checkout and elaboration.
`lanes.csv` includes 2,179 distinct source bit, destination bit and route
combinations, including 1,153 on the original clock. `pairs.csv` keeps
only distinct clock nets. To compare register pairs, add
`--report path/to/cdc_report.json` for a full Earlgrey run.
`observations.csv` covers all 30 combinations of the three sources
and ten receivers. The 20 disjoint controls have no data, selector or
enable path in this cut. A missing positive has zero matches. A control
with an unobserved endpoint has blank counts. Multiple matches stay
visible. A pair match does not check individual lanes in the report.
