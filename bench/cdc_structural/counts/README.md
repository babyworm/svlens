# Masked bit-count checks

[lanes.sv](lanes.sv) is an original two-clock request-vector example.
The six masked checks read one launch FF each. The unmasked population
test depends on both launch FFs. Two forced ones make the final one-hot
test named `blocked` false for every input.

[labels.csv](labels.csv) lists all 16 FF pairs. A 1 means at least one
single-bit change in that launch FF affects the next captured value.
Each live pair crosses asynchronous clocks without a synchronizer. Score
a CAUTION or VIOLATION on `Ac_cdc01` once per pair. Count missing
positives as misses and report failed analyses separately.

From this directory, with Verilator on PATH, run the following.

```sh
python3 check_labels.py
svlens cdc --top top lanes.sv --sdc ../clocks.sdc --strict --format json -o reports
```

The [shared checker](../check_lanes.py) replays all 16 launch values and
checks each capture against all single-bit changes. The expected CLI exit
status is 8 for eight violations. The labels cover binary values only.
They do not establish behavior during metastability or for X/Z inputs.

The bit model handles integral inputs to `$onehot`, `$onehot0`,
`$countones` and `$countbits` with one constant binary control. Each call
accepts up to 4,096 input bits and visits up to 16,384 graph nodes. An
unresolved or opaque input, including a live X/Z literal, can leave the
check unproven. Additional controls and variable controls are outside
this model.

## Data-hold witnesses

Run `python3 check_hold.py` to simulate the actual
[payload](../../../tests/cdc/hold/payload_hold.sv) and
[control](../../../tests/cdc/hold/hold_rules.sv) modules with Verilator.
[hold_replay.sv](hold_replay.sv) runs each sequence twice from reset,
changing one late input bit. A and B denote rising source and destination
clock edges. These schedules assume free clocks.

| Top | Edges | Observed effect |
| --- | --- | --- |
| `open_kind` | ABBAB | A zero word enables a late reload via `$onehot0`. The receiver reads 0 or 1. |
| `open_nested_count` | ABBBAAAB | A second launch changes the count-derived clear control. The receiver clears to 0 or retains 1 before the second request arrives. |
| `raw_function` | ABBB | The payload stays at 0x0f. Changing pin `d[4]` selects 0xf0 or 0x0f at the receiver. |

The first two violate data-hold. The last has an unsettled mode input
despite the stable payload. The paired runs demonstrate these specific
dependencies. They do not exhaust every possible clock schedule.

The counterexample for `open_kind` identifies a copy. For
`open_nested_count` it identifies the next value of `u_rx.data_b[0]`
as dependent on `u_tx.data_a[0]`. The synchronized request already
matches the acknowledgement. The normal data load is disabled and the
late change affects only whether the receiver clears its previous value.

[witness_lanes.sv](witness_lanes.sv) checks which reader the diagnostic
names. Lane 0 always copies. Lane 2 cannot read until the second receiver
edge. Only lane 1 has a conditional read on the first edge. With `send`
and `aux` high, the replay sends a 1 followed by a 0, each sampled once.

| MODE | Lane 1 behavior | First and second values | Expected first-edge trace |
| --- | --- | --- | --- |
| 0 | Invert | 0, 1 | Next value of `data_b[1]` depends on `data_a` |
| 1 | Copy | 1, 0 | `data_b captures data_a` |
| 2 | Set or retain | 1, 1 | Next value of `data_b[1]` depends on `data_a` |
