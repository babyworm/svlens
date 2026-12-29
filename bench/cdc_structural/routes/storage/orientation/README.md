# Mixed packed dimensions and constrained column reads

Each design stores two four-bit words on one clock. Columns 2 and 3 have asynchronous reset. Columns 0 and 1 and the receiver `q` have no reset. A dynamic row read feeds a selected column to `q`. A fixed address bit can exclude an entire reset field even when the other address bit is free.

## Replay

Use Python 3.10 or later, Icarus Verilog (`iverilog` and `vvp`) and Yosys with Slang. Run the first command here to verify all labels independently. The next two commands export one case and run svlens on it.

```sh
python3 -B check_orientation.py
python3 -B -c 'from check_orientation import cases; print(next(rtl for name, rtl, _, _ in cases() if name == "rows_up_fixed_low"))' > /tmp/field-read.sv
svlens cdc --top top /tmp/field-read.sv --extended-checks --format all -o /tmp/field-read-report
```

The example selects `word[{1'b0, col}]`. Only `mem[0][1:0]` and `mem[1][1:0]` can reach `q.D`. Both reset fields are excluded. Changing the prefix to one selects both reset fields instead. Compare only `Rdc_crossing` findings with destination `top.q`. Other reset checks address separate questions.

## Labels

[labels.csv](labels.csv) gives the selected column for each of the four binary values of `{bank, col}` in increasing order. Both row values are always possible. The eight selectors cover literal indices, an unsigned one-bit index, a free index and concatenations with one fixed bit.

[check_orientation.py](check_orientation.py) exports `cases()`, yielding `(name, rtl, pins, rdc)` for 16 designs. The `rows_up` layout declares `[0:1][3:0]` and `cols_up` declares `[1:0][0:3]`. Each key in `pins` names a source FF field without the `top.` prefix. Its value is the set of local Q offsets reaching `q.D` as data. The rightmost bit in each declared field has offset zero. Empty sets retain negative controls. The `rdc` set contains the reachable fields with asynchronous reset.

| Unit | Present | Absent |
| --- | ---: | ---: |
| Individual Q bit to q.D | 64 | 64 |
| FF field to receiver | 44 | 20 |
| Reset field to unreset receiver | 20 | 12 |

Yosys maps the original RTL to single-bit FFs and muxes. The checker identifies each stored Q bit by tracing its enable mux to the data input, verifies its feedback and reset, and walks the receiver input back to the reachable FFs. Icarus loads every eight-bit data pattern, holds writes disabled and samples all eight addresses before and after asserting reset. The checker compares all 65,536 captures with the table.

These labels measure local connections and reset exposure. Actual reset sequencing, metastability and design safety require separate analysis.
