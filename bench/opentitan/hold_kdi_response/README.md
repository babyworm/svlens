# Earliest OTP response writes after a KDI grant

This test extracts the control logic that drives all three shared
response register groups in Earlgrey. It does not read svlens results.
The [labels](expected.csv) use OTP rising edges. Edge 0 is the edge at
which a client receives a grant in the OTP domain. All intervals include
both endpoints.

| Sender | Write enable proven low | Earliest possible enable in the extracted model |
| --- | --- | --- |
| `nonce_out_q` | 0 through 4 | 5 |
| `key_out_q` | 0 through 5 | 6 |
| `seed_valid_q` | 0 through 10 | 11 |

These bounds apply to a write enable. A write need not change a bit.
They provide one input to a CDC hold check. A receiver also needs a
correctly initialized handshake and a bound on how many OTP edges can
occur before capture. No receiver clock, clock ratio, metastability
or whole-chip reachability is modeled here. The three next-edge
witnesses do not establish CDC defects.

## Scope of the proof

The [extractor](response.py) checks the OTP clock, reset, client
request names, grant-to-ACK mapping and the OTBN request tie-off. It
keeps the actual D logic for 19 state bits, including the 10-bit KDI
FSM, two 2-bit counters and the arbiter's 5-bit priority mask. Only
the control lanes of the arbiter's packed bundle are needed. The
extraction fails if another register feeds the retained logic.
The [miter](miter.sv) takes one OTP edge at each step with reset
inactive throughout. No payload, entropy data or cryptographic
operation is part of the model.

All initial bits are free. The only constraint in each prefix proof is
an asserted KDI grant at edge 0. Both Flash requests, both SRAM requests,
escalation, enable and external handshake inputs can vary on each edge.
This includes input sequences that physical producers may never generate.
The actual arbiter and KDI FSM decide which grants and updates occur.
A separate SAT check covers each of the four connected grant lanes.

A grant requires `FinishSt`. The next request must pass the idle and
load states before the first write can occur. For each group the script
proves its enable is zero at every step through the listed last clear
edge. It then requires a satisfying trace with a write exactly one
edge later. The nonce trace starts with a Flash data grant and switches
to an SRAM main request. The other traces start with an SRAM main grant
and switch to a Flash address request. The controls keep escalation Off.
The exposed `ack` is the EDN response input, not the KDI grant. Its timing
is free, including responses that would arrive too early for a real EDN
transfer. A more detailed producer model may lengthen the interval.

## Replay

Use the [pinned filelist](../README.md) at OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355` with Yosys and Slang on PATH.
From the repository root run

```sh
b=bench/opentitan/hold_kdi_response
out=build/kdi-response
python3 -B "$b/response.py" --output "$out"
diff -u "$b/expected.csv" "$out/results.csv"
(cd "$out" && yosys -Q -s prove.ys)
python3 -B "$b/test_response.py" -v
```

The runner shares [RTL hashes](../hold_kdi_idle/sources.sha256)
with the [response gap experiment](../hold_kdi_idle/README.md).
Optional `--net PATH` accepts a trusted flattened Yosys JSON from
that checkout. Confirm its provenance separately. The output includes
the extracted control module, proof script, log, three WaveJSON
witnesses and `results.csv`. SAT step 1 corresponds to edge 0. The CSV
is written only after all three proofs and seven existence checks pass.
