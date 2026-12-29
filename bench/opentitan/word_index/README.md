# Earlgrey word selection

This dataset checks which source FF bits connect to the D pins of a
64-bit read register and a two-entry response FIFO. The labels come from
[OpenTitan ed044fc](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355).
The [input hashes](sources.sha256) identify the upstream files. The
12 small circuits are original reductions and controls. They run
independently of a checkout or an analyzer report.

## Read the labels

```python
from bench.opentitan.word_index.check_words import cases, top_pairs

rtl, pins = next((rtl, pins) for name, rtl, pins in cases() if name == "loop_valid")
assert pins["payload"] == {(0, 0, "control")}
assert pins["mask"] == {(0, 0, "control")}
assert sum(len(active) for src, dst, active in top_pairs()) == 6528
```

`cases(view="mapped")` yields a name, standalone SystemVerilog and per-source
sets of `(Q offset, D offset, role)` triples. Roles follow RTL use. For
example, a payload bit that selects one of two values is a control.
`view="settled"` labels isolated bit changes that can change the capture.
All other pairs among the named FFs are negative. Offsets count from the
rightmost bit. The destination in each reduction is `q`.

[The top-level table](top.csv) describes the 11 original register pairs.
Each listed source offset has a gate path to every destination offset
0 through 63. `top_pairs()` expands that table into hierarchical names
and sets of `(Q offset, D offset)` pairs. Compare **unions** of the paths
for each register pair. A whole-word path can cover all the byte
intervals of a second path, so a change in the number of intervals alone
does not establish a change in bit connectivity.

| Destination | Register pairs | Candidate bit pairs | Connected | Absent |
| --- | ---: | ---: | ---: | ---: |
| Read register | 10 | 16,640 | 4,224 | 12,416 |
| Response FIFO | 1 | 10,496 | 2,304 | 8,192 |
| Combined | 11 | 27,136 | 6,528 | 20,608 |

## Small cases

Run with Python 3.10+, Yosys including Slang and Icarus Verilog.

```sh
b=bench/opentitan/word_index
python3 -B "$b/check_cases.py"
```

* The byte-loop cases model the [adapter write path](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_adapter_sram.sv#L187-L227).
  `loop_alias`, `loop_literal` and `unrolled_alias` select the same low
  bit using a constant signal, a literal and an expanded loop.
  `loop_valid` guards the whole loop and consumes the default word when
  valid is low. `loop_last` selects bit 31. `loop_reverse` reverses byte
  order, so output bit 13 uses payload bit 21 and mask bit 1. `loop_slot`
  writes one of two words using a registered selector.
* `read_guard` requires opposite values of the same write enable for
  payload propagation and consumption. The mapped graph retains the
  low data and mask paths. Neither changes the settled output.
* `flags_1` and `flags_3` isolate the [indexed byte update](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/vendor/pulp_riscv_dbg/src/dm_mem.sv#L314-L322).
  A one-bit selector can update bytes 0 and 1. A three-bit selector can
  update all eight. Only bits 0 and 1 in a selected byte can change.
* `lookup_1` isolates the [two-word selection](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/vendor/pulp_riscv_dbg/src/dm_csrs.sv#L211-L217)
  used at line 290. The four-bit intermediate is narrowed to one bit.
  `lookup_3` is an eight-word control. Data stays in the same bit
  position within each selected word.

[check_cases.py](check_cases.py) traces mapped FF pins and uses a SAT
comparison against an independently expressed selector after a launch
and a capture. Icarus 12.0 cannot elaborate the variable outer index in
the packed loop assignment. It runs the Slang-Yosys mapped circuit.
The 180,776 binary samples cover every control pattern with zero, each
one-hot input and all ones. The verifier checks the captured values and
isolated bit changes. The mapped view has 537 positive pairs and the
settled view has 535 among 11,489 candidates.

## Original FF pins

Use an existing flattened Slang JSON from the
[Earlgrey MIO setup](../pinmux_outputs/README.md) and the pinned checkout.

```sh
python3 -B "$b/check_top.py" --checkout bench/opentitan/.ot-src --net /path/to/net.json
```

[check_top.py](check_top.py) extracts the two receiver cones from the
cached file. The read path stops at FF outputs. The response path
includes both actual ports of the four-word request FIFO, with its write
inputs free. Yosys `memory_map` produces all 164 storage FFs. Each 41-bit
word contributes offsets 32–40 to response selection. The low 32 bits
of that word do not feed the response FIFO D pins in this step. The
checker accounts for the difference between array declarations and
the named generate blocks containing the writers.

The two mappings agree for Yosys 0.72+34 (`f91aacab1`). One uses
`techmap; opt_expr; opt_clean`, the other adds `opt`. These are structural
labels for these cuts and synthesis stages. Changing the surrounding
logic or mapping can change which paths remain.

The request FIFO feeding the read register contains two 106-bit words.
The [packing](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_fifo_sync.sv#L32-L57)
places the payload at offsets 22–53 and 128–159. The single-hart
[read selector](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/vendor/pulp_riscv_dbg/src/dm_mem.sv#L98-L110)
reads only bit 0 of each payload, giving mapped offsets 22 and 128.
The [SAT comparison](pair.sv) independently proves that changing either
or both payloads cannot change any read-register D bit. The adapter
passes payload only on writes, while the read selection consumes it
only on reads. A separate state toggle must be able to change a result.

These checks quantify over arbitrary current FF states. They make no
claim about reset reachability, transactions over multiple cycles,
delays or CDC safety.
