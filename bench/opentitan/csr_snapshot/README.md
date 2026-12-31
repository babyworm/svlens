# Register readback snapshots

Two register interfaces share status fields. One interface copies the
fields before the other fills in private data. Which values can each
receiver see at that point in the block?

The example comes from [OpenTitan ed044fc, lc_ctrl.sv lines 264–299](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/lc_ctrl/rtl/lc_ctrl.sv#L264-L299).
The assignment to `tap_hw2reg` on line 282 precedes the software claim
assignment on line 285. The two interfaces then set their own claim
fields and use their own claim tests to select additional data.

## Standalone cases

[snapshot.sv](snapshot.sv) is an original two-clock reduction. Each
receiver reads six bits. Bits 1:0 carry shared status, bits 3:2 carry
a private owner and bits 5:4 carry conditionally selected data.
[check_snapshot.py](check_snapshot.py) generates four copies of the
experiment and labels all data and control paths. A missing edge stays
in the reference population.

| Case | Copy point and later assignment | First owner controls at receiver B |
| --- | --- | --- |
| `snapshot` | Copy before A sets private fields | none |
| `late` | Copy after A sets private fields | bits 4 and 5 |
| `clear` | Late copy, then clear both copied payload bits | none |
| `partial` | Late copy, then clear copied payload bit 0 | bit 5 |

Run from the repository root with Python 3.10+, Icarus and Yosys with
Slang. The verifier simulates all 256 binary inputs per circuit in RTL
and again after lowering. It compares every capture to an independent
integer model, flips each individual launch bit and traces all receiver
D pins to launch Q pins. The two criteria agree on the four examples.

```sh
python3 -B bench/opentitan/csr_snapshot/check_snapshot.py
```

`cases()` returns a name, standalone RTL and a dictionary keyed by
(launch FF, receiver FF). Each set holds (Q offset, D offset, role)
triples. Roles are `data` and `control`. An empty set is a negative label.
The four circuits have 86 positive triples among 768 candidates.

## Original readback ports

Use the [pinned input hashes](sources.sha256) and a flattened Yosys-Slang
netlist from the [Earlgrey MIO setup](../pinmux_outputs/README.md).
The verifier reads that file locally without running svlens. To compare
the generated graph, run the second command on the same revision.

```sh
python3 -B bench/opentitan/csr_snapshot/check_snapshot.py --checkout bench/opentitan/.ot-src --net /path/to/net.json
python3 -B bench/opentitan/score_pins.py /path/to/cdc_network.json --strict
```

`top_labels()` enumerates four senders and two 32-bit receivers under
`top_earlgrey.u_lc_ctrl`. Both `u_reg.u_reg_if.rdata` and
`u_reg_tap.u_reg_if.rdata` receive success at offset 1 and overflow at
offset 2. Each of the two eight-bit claims reaches its own readback
port as eight corresponding data bits and controls selection across all
32 positions. Neither claim reaches the other port.

This yields 20 data and 512 control triples. Of 2,304 candidate triples,
1,772 are absent. The same Q/D pair can have both roles. The independent
walk preserves buffer and mux lanes, marks mux selects as controls and
follows every input of other operators conservatively. It stops at the
first register boundary. The result checks structural dependencies. The
original readback registers share a clock. The two-clock reductions test
warning behavior separately.
