# Enabled second-stage registers

These original SystemVerilog cases check whether an explicit self-assignment
changes the classification of a two-stage crossing. The source register
`top.src` runs on `src_clk`. The first register `top.first`, local controls
`en` and `side`, and second register `q` run on an unrelated `dst_clk`.

[labels.csv](labels.csv) fixes ten second-stage statements and their roles.
[check_labels.py](check_labels.py) expands each statement in [top.sv](top.sv)
with no reset, synchronous reset and asynchronous reset. Only `q` is reset,
active low to zero. Each of the 30 designs scores one `top.src` to
`top.first` pair under `--top top`.

| Role | Cases | Required structure | Expected Ac_cdc01 |
|---|---:|---|---|
| copy | 18 | On enable, only `first` reaches D. Otherwise `q` holds its value. | INFO, two_ff |
| mixed | 3 | A mux selects `first` or a competing registered value. | VIOLATION, none |
| control | 6 | `first` drives the enable, directly or through XOR, even when D also reads `first`. | VIOLATION, none |
| external | 3 | A primary input controls an explicit feedback mux with no destination-domain register on the enable. | VIOLATION, none |

Run `python3 -B check_labels.py` here with Yosys on PATH. The checker
elaborates each design, runs `proc; opt`, checks clock and reset pins,
and classifies data and enable wiring without reading any CDC report.
The six copy forms all produce the same enabled FF for each reset mode.
To replay a case, write the RTL yielded by `designs()` for its ID, such as
`override_async`, to a separate file. The template itself is `implicit_none`.

The labels describe binary structural behavior. With an unknown enable,
a ternary can propagate X where an `if` would hold. The cases make no
claim about analog settling time, reset release, or whether every source
transition is sampled.
