# CDC structural review cases

Use the [structural scorecard](score/README.md) to compare builds on the
separate bit routing, task and synchronizer datasets. It counts labeled FF
pairs even when the report omits a crossing.

These 20 pairs of flat SystemVerilog modules exercise three policies for
asynchronous 10 ns and 13 ns clocks. The circuits are original examples.
Each file defines its own `dut`. Compile one at a time. Use a common
startup reset, release it away from active edges, and let local mode and
clear signals vary during operation. There are no waivers.

[labels.jsonl](labels.jsonl) gives the first 12 pairs' file ID, SHA256, family, pair,
expected alert (`positive` = 1) and ring length where applicable.
Each pair includes a control and a violation of the specified policy.

* **tap** checks the first synchronizer stage for an extra functional FF
  consumer. Only the dedicated second stage should consume it.
* **between** checks that the next FF directly samples the first stage.
  Moving pause, inversion, flush or override logic after the second stage
  can change latency. The label only scores the placement of the logic.
* **bus** checks the registered code for a 6, 10, 12 or 14 slot ring. One
  source tick either holds or advances one slot. The code must change by
  at most one bit, including wrap. The controls use a contiguous segment of
  reflected Gray order with complementary binary endpoints. XOR with the
  initial code makes slot zero encode as zero. The binary alternatives
  have a multi-bit change. Assume inter-bit skew below a source period.
  The label makes no claim about reset release, FIFO behavior or timing.

The [second set](rings/labels.jsonl) adds eight pairs under the **bus**
policy and its rule mapping. Compile the [RTL](rings/rtl) with the same
constraints. The `twisted` cases compare one shift with multiple shifts.
The `folded` cases reverse the Gray sequence in the second half of a
cycle and test a mutation at the boundary. The `fsm` cases use explicit
next-state tables and swap two states in the mutation. `delay` counts
the source ticks between slot selection and publication of the code.

For example, from this directory run the following on the six-slot control.

```sh
svlens cdc --top dut --sdc clocks.sdc --extended-checks --sync-stages 2 \
  --strict --format json -o reports rtl/97c9be95f4cbb7f26746.sv
```

Score the target crossing from `dut.tx` to `dut.meta` in domains `clk_a`
and `clk_b`. Count one alert per design for a CAUTION or VIOLATION in the
family's [mapped rules](mapping.json). Other findings have a separate
scope. Report failed analyses and absent endpoints separately. Keep them
in the positive denominator for recall. Compare tools under the same
clock constraints and stage requirement. [open2.yaml](open2.yaml) supplies
the OpenCDC settings. A quiet control is evidence for the selected rule only.

The scalar labels were checked against elaborated register connections.
For each bus, independent simulation covered a full cycle with pauses.
For the first set a separate state traversal also followed both update
values from reset. These public examples are regression inputs and were
used in tool development.

[Register path cases](routes/README.md) independently check which source bits and controls reach each receiving FF. Score them separately from the flat pairs.
