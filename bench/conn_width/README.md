# Packed width loss

These 48 authored RTL cases test whether a cast or an implicit conversion drops high bits before they reach an equally wide consumer. Each consumer is a separate example, even when several share a producer.

In [labels.json](labels.json), each character of `lanes_msb_first` names the input ordinal copied to that output position. The first character describes output bit 7. A dash means a constant zero. Run `python3 check_oracle.py` with Yosys on PATH to compare all lanes independently with the flattened [RTL](packed.sv). An absolute path to Yosys can also be passed as the first argument.

`lost` gives the inclusive input ordinals for an expected `WIDTH_MISMATCH` error, or null for a control. The policy treats an explicit field selection as intentional. Hence `sliced` and `padded` implement the same function but only `padded` discards bits at a width conversion. A second operand can restore discarded bits, including in another position. Repeating a truncated value cannot recover them.

`selected` marks controls that observe only part of the input, including deliberate bus splits and a gap in the middle. `net` names the local wire at the conversion when it differs from the producer's output binding. `cast: false` denotes implicit truncation. In `wrapped` the narrow wire is inside an intermediate module. In `partial` the receiver explicitly selects just two of its local wire's four lanes.

The ten `comb_*` cases use an unconditional blocking assignment per `always_comb` block. Five drop bits 7 through 4, including `comb_signed`, which copies bit 3 into the high positions after truncation. The other five select fields, restore bits or leave an internal gap. Yosys lowers the processes before checking all output positions.

The 18 chained cases resize 8 bits to 6 and then to 4. `twice` and `cast_twice` lose bits 7 through 4. In `recover_middle` and `move_middle`, another operand recovers 5 and 4, leaving only 7 and 6 missing at the first conversion. `middle_gap` restores 7 and 6 instead. The remaining internal gap is outside this high-bit truncation rule. Selection or reordering before a later conversion also prevents attributing a high-bit loss to the original producer.

Run `python3 check_chain_matrix.py /path/to/svlens` with Yosys on PATH or supply its absolute path as a second argument. The script generates 1,188 related cases across every decreasing pair of intermediate widths below 8, both declaration directions and both signedness choices. It checks each expected truncation against Yosys wire IDs and compares the reported high-bit range. There are 564 positive cases and 624 controls, including partial recovery, intentional selection and internal gaps. These generated cases exercise one rule family.

Run `svlens conn packed.sv --top packed_casts --format json -o out` to analyze the cases. The regression in `tests/test_conn_width_pairs.py` checks the findings and lane maps without requiring Yosys.
