# Blocking assignments at two observation points

These 21 original examples use `tmp` inside one `always_comb` block.
`snap_q` samples a value computed partway through the block. `exit_q`
samples the value left in `tmp` when execution finishes. Both sample on
`dst_clk`. The five scalar inputs launch on `src_clk`.

[labels.csv](labels.csv) gives each statement sequence and the source FFs
that can affect each receiver. Each letter is one FF. The other letters
from `abcds` are negative controls. In `simple`, for example, only `a`
reaches the snapshot and only `b` reaches the exit. The same wire name
at the two reads does not imply a shared set of inputs.

```python
from bench.cdc_structural.routes.comb_order.check_order import cases

name, rtl, labels = next(cases())
assert name == "simple"
assert labels == {"snap_q": {"a"}, "exit_q": {"b"}}
```

Run the independent check from the repository root with Icarus and Yosys.

```sh
python3 -B bench/cdc_structural/routes/comb_order/check_order.py
```

Icarus captures all 32 binary launch combinations per design. A flip in a
single source establishes an observable effect if the sampled value changes
at least once. Independently, Yosys lowers the processes and the checker
walks the logic from each receiver D pin to the launch Q pins. The two
criteria agree on these inputs.

| Receiver | Connected | Absent |
| --- | ---: | ---: |
| `snap_q` | 60 | 45 |
| `exit_q` | 51 | 54 |

These are pin-level dependencies. A path may serve as data or control.
The test does not model physical delays or check data-hold.
