# Packed inputs to automatic tasks

[lanes.sv](lanes.sv) passes two FFs from different clocks to a task.
Only one bit reaches `first` on `clk_b`. [labels.csv](labels.csv)
identifies its driver for each `MODE`. Each mode has two variants.

| Driver | STAGES | Expected structural result |
| --- | --- | --- |
| `src` on `clk_a` | 1 | Violation from `src` to `first` |
| `src` on `clk_a` | 2 | Two-FF synchronizer reported as information |
| `side` on `clk_b` | 1 or 2 | No cross-clock dependency |

The examples include a task that assigns a module FF, a task that
copies its output to a local temporary before an FF write, ascending
indices, opposite argument ranges and a nonzero-based part-select.

From this directory run `python3 check_labels.py` with Yosys on PATH.
The checker synthesizes all 20 variants and verifies each positive-edge
FF's clock and immediate D input independently of svlens. To inspect one
variant, run the following.

```sh
svlens cdc --top top lanes.sv -G MODE=0 -G STAGES=1 --sdc ../clocks.sdc --strict --format json -o reports
```

The structural labels assume asynchronous clocks. They do not establish
that a pulse is long enough to reach the receiver.
