# Dynamic selection of a packed page

[pages.sv](pages.sv) exercises a fixed field read after one, two or three
dynamic packed array indices. Eight single-bit FFs launch on `src_clk`.
One FF, `first_q`, captures on the unrelated `dst_clk`. The tests include
both a field sampled as data and a field controlling capture.

[labels.csv](labels.csv) lists one directed pair per case and source.
Set the integer `CASE` parameter to the value in the first column.
`check_pages.cases()` yields `(name, rtl, expected)` tuples without
requiring Yosys. Each `expected` dictionary maps the eight local FF names
to their roles at `first_q`.

| active | role | Expected connection |
| --- | --- | --- |
| 1 | data | A data input of the captured bit can depend on this source. |
| 1 | control | The source can change a relevant row selection or the capture enable. |
| 0 | absent | No edge from this source to the receiver. |

Score even a source omitted by the tool. A displayed path through a
different field, including one attached to an informational message,
does not qualify as an active path to the captured bit.

## Independent verification

Run from the repository root with Python 3 and Yosys with Slang on PATH.

```sh
python3 -B bench/cdc_structural/routes/pages/check_pages.py
```

The [checker](check_pages.py) lowers the RTL to one-bit muxes, inverters
and positive-edge FFs. It checks the clock pins and all eight launch
data inputs before tracing the receiver D pin. Any path through a mux
select is control, including the data of a mux that drives an enable.
Each circuit also runs through all 512 binary states of its nine FFs.
Holding the other eight bits fixed, toggling one launch must be able
to change the next receiver bit exactly when the source is active.
These circuits have no mixed-role launch or insensitive structural path.

The 64 labels include 14 data, 28 control and 22 absent pairs. Cases 0–2
increase the number of dynamic indices. Case 3 fixes the middle index to
zero. Changing that constant to one exchanges which pair of fields is
visible. Cases 4 and 5 reverse the mux arms and vary the declaration
direction of a packed member or array. Case 6 selects an array within a
selected record. Case 7 uses a nested member as the capture enable.

## Scope

These original circuits isolate a pattern in lowRISC OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`,
`hw/ip/flash_ctrl/rtl/flash_mp.sv` lines 228–239. The original logic
selects a page by bank, type and address before reading permissions.
The tests reduce each index to one bit and use independent launch FFs.
Their labels cover the reduced next-state expressions. They establish
neither full-chip reachability nor physical CDC timing.

## Indexed writes and trace budget

[writes.sv](writes.sv) writes one bit of two banks with two entries each.
The lock bit below the entries and the spare above them separate the banks.
The receiver takes a fixed value field. The table below covers each of the
four receiver slots. The checker runs Yosys SAT from all eight launch
states and looks at the receiving Q after one step.

| FIELD | Written member | Data | Control | Absent |
| --- | --- | --- | --- | --- |
| 0 | value | data_q | bank_q, page_q | none |
| 1 | flag | none | none | all three |
| 2 | lock | none | none | all three |

[guards.sv](guards.sv) checks trace completeness separately. It uses a
single clock and expects no crossings. Eighteen enable FFs and the address
control 256 two-bit words. With a full-word write, adjacent control
destinations form one continuous interval. Replacing the assignment with
`next_d[j][addr][0] = data[j];` leaves every odd bit untouched. Those
control spans cannot merge across the holes. The latter test must show
the 4,096-route limit and retain a witness for each of the 20 input FFs.

Run the read, write, gap and 256-row budget tests from the repository root.

```sh
python3 -B tests/test_cdc_routes.py build-release/svlens -k dynamic_ -k indexed_writes -k guard_intervals
```
