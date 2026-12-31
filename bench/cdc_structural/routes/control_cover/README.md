# Control and data pins in wide selectors

The labels describe which launch Q pins reach each capture D pin in the
unoptimized RTL. A route through a mux select is **control**. A route
through the mux data inputs without any select is **data**. One Q/D
pair can have both roles. Repeated routes with the same role count once.
Only in-range values of `pick` are considered.

* [roles.sv](roles.sv) uses buses of 3,969, 4,097 and 4,225 bits.
  `covered` and `joined` use the selected bit as a guard. `mixed` and
  `updated` also use it as data. An unconditional overwrite removes the
  tag from `last_wins`. Both bits of `hole` and `rects` depend on all three
  source bits. Checking the two axes separately could miss the specific
  connection from `src[1]` to `hole[0]`.
* [hard.sv](hard.sv) places `tag_q` at either end of 4,032 or 4,096
  independent word FFs. It controls the default value and supplies data
  when `update` selects the tag. The word FFs share the destination clock.
* [sparse.sv](sparse.sv) uses 4,097 bits. The source bits reaching `q`
  are 0 and 1 in `low`, all three in `all`, and only 0 and 2 in `gap`.
  The reduction at `pick=3` distinguishes `low` from `all`.

## Replay

Run from the repository root with Python 3.10+ and Yosys on PATH.

```sh
python3 -B bench/cdc_structural/routes/control_cover/check_cover.py
```

`cases()` in [check_cover.py](check_cover.py) yields `(name, rtl, pins)`
without running an external tool. Each RTL string is a standalone module
named `top`. Keys are `(launch, capture)` without the `top.` prefix.
Values are sets of zero-based `(Q_bit, D_bit, "control" or "data")`
tuples. An empty set marks an absent pair. For example,
`pins["tag", "last_wins"]` is empty in each `roles` case.

The checker uses [read_pins](../check_wide.py) to lower processes with
Yosys, checks FF clocks and inputs, then traces the capture pins back
through muxes, reductions and indexed reads. It checks 16,391 pin and
role combinations in 10 designs, including 16,256 same-clock word
connections. The labels describe structural reachability only.
They make no claim about CDC safety, timing or trace storage limits.
