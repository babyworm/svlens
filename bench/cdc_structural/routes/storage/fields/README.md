# Receiver identity after an indexed field write

Two receiver chains can sample the same column in different words. Their source FFs can hold different values. Combining the chains as duplicates would change the design.

[The generator](field_cases.py) returns `(name, rtl, duplicate)` from `cases()`. Each design has a two-word, four-bit-per-word store updated on clock `a`. Two independent chains on clock `b` sample the store through `ff0` followed by `q0` and `ff1` followed by `q1`. The label is true exactly when both first stages sample the same physical storage Q bit.

## Replay

Use Python 3.10 or later and Yosys with Slang. Run here to check all 32 labels independently, then optionally export one reproducer.

```sh
python3 -B check_fields.py
python3 -B -c 'from field_cases import cases; print(next(rtl for name, rtl, _ in cases() if name == "packed_partial_rows"))' > /tmp/field.sv
svlens cdc --top top /tmp/field.sv --extended-checks --format all -o /tmp/field-report
```

## Expected pins

Packed and unpacked arrays each have ascending and descending variants. For each layout, `partial` updates flat offsets 1, 2, 5 and 6. `scalar` updates 1 and 5. `full` writes both payload bits and two padding bits to the selected word. The rightmost declared word occupies flat offsets 0 through 3. For example, `packed_partial_rows` writes `mem[idx][2:1] <= d` when enabled and reads `mem[0][1]` and `mem[1][1]`.

| Receiver pair | Flat Q offsets | Cases | Duplicate | Possible q0, q1 |
| --- | --- | ---: | --- | --- |
| same | 1, 1 | 12 | yes | 00, 11 |
| rows | 1, 5 | 12 | no | 00, 01, 10, 11 |
| lanes | 1, 2 | 8 | no | 00, 01, 10, 11 |

The scalar write has no second payload column. A tool can number a partial FF locally. Different coordinates in this table must still refer to different storage Q pins. For svlens, inspect the `duplicate=` rationale on crossings to `top.ff0` and `top.ff1`. The rule number alone can include other bus or reconvergence concerns.

## Independent checks

[The checker](check_fields.py) maps the memory to single-bit FFs with Yosys. It verifies the storage write footprint, including Q-to-D feedback on untouched bits. It follows both receiver stages and compares the storage Q identities at the first-stage D inputs.

Four SAT queries per design test the output pairs above. Step 1 resets the launch FFs. Steps 2 and 3 load enabled writes to addresses 0 and 1 with free payloads. Further writes are disabled. The last write is visible in storage at step 5. Two receiver steps later the checker observes both outputs. Of 128 queries, 104 admit a witness and 24 are unsatisfiable.

This binary schedule advances both clocks together. It illustrates when the sampled data can differ. The structural label makes no claim about physical metastability, independent arrival times, bus coherence or CDC safety.
