# CDC register network

`svlens cdc --format json --network-json` writes `cdc_network.json` beside
[cdc_report.json](cdc_report.md). The HTML viewer embeds this graph as
`network-data`. The graph records dependencies between FFs, including
same-clock pairs without a crossing diagnostic. Use
the node indices for identity. Distinct register nodes can share a name.

For index `i`, `edges[i]` starts with launch node, capture node and flags.
The remaining values, if present, refer to representative RTL paths.
Flag 16 denotes control only and 32 denotes both data and control. Flag
64 marks a partial trace for this pair. Missing dependencies in a partial
trace cannot be counted as absent. For a masked write that reaches a
memory expansion limit, a whole-word dependency may cover unrelated
columns. Read the destination node's `trace_issues` and optional
`trace_site` even without `--extended-checks`. The issue kinds match
[`Setup_trace`](cdc_report.md) in the extended findings.

## Reading bit mappings

Use `edge_bits[i]` as an index into `bit_maps`. A null index means that
no mapping was exported. Multiple edges can share a mapping.

* `primary` and optional `alternate` describe the examples. Two paths
  can have the same mapping. An edge can also retain a mapping without
  an ordered path.
* `more`, when present, contains the rest of the retained ranges. Use
  the edge index to look up their paths in `more_paths`.
* `count` is the number of ranges, including the examples. It counts
  mappings, not individual bits. Older HTML exports may contain fewer
  examples than `count` and omit `more`. Check the count before using
  an absent lane as evidence.

Each range has `source` and `dest` pairs of zero-based FF offsets, lower
bound included and upper bound excluded. Offset zero starts at the right
bound of a packed declaration. The viewer translates the offsets into
declared indices when it has sufficient layout information.

| `kind` | Meaning |
| --- | --- |
| `aligned` | Corresponding positions in two equal spans. Logic can modify each value. |
| `broadcast` | One launch bit contributes to all indicated destination bits. |
| `dependency` | A data dependence between ranges. An exact lane correspondence is unavailable. |
| `control` | A guard or selector affects the destination span. For multi-bit spans `aligned: true` pairs corresponding positions. |

### Repeated memory columns

A uniform read can carry `source_repeat` on `source`. A uniform write
can carry `repeat` on `dest`. The outer interval encloses all copies,
including gaps. Use the positive `stride` and `count` to recover each
row. The `aligned` flag inside the descriptor pairs equal offsets in
the two slices. When false, every source bit in the slice can affect
every destination bit. The outer `kind` distinguishes control and data.

With both descriptors, alignment agrees on both ends. Consider every
read row with every write row. These are possible structural paths,
without a guarantee that a given address combination is reachable.
Skipping either descriptor can overestimate the set of connected pins.

For example, `source: [0,2]`, `dest: [1,11]` and
`repeat: {"stride":4,"count":3,"aligned":true}` map source bit 0 to
offsets 1, 5, 9 and bit 1 to 2, 6, 10. These are structurally possible
rows. Only the addressed word is written in a transaction. The HTML
viewer uses `[*]` for an entire repeated dimension and accepts a concrete
`[row][bit]` in both the launch and capture filters.

In the reverse direction, `source: [1,11]` with the same descriptor
under `source_repeat` and `dest: [0,2]` maps offsets 1, 5, 9 to receiver
bit 0. The other three offsets map to bit 1.

A fixed address bit can make `source_repeat.stride` a multiple of the
word width. For instance, a read of the even rows of `mem[0:1023]` with
8-bit words uses source offsets `[8,8192]`, stride 16 and count 512.
The first offset represents `mem[1022][0]`. The rightmost row has offset
zero. The viewer labels these rows as `[0,2,…,1022]` in declaration order.
Multiple runs can have the same destination pins. Take the union
of the actual mappings, including `more`, to reconstruct the read.

Check the trace flag separately before inferring completeness.

```python
def mappings(network, i):
    key = network["edge_bits"][i]
    if key is None:
        return None
    item = network["bit_maps"][key]
    rows = [item[k] for k in ("primary", "alternate") if k in item]
    rows.extend(item.get("more", []))
    return rows if len(rows) == item["count"] else None


def slices(lane, side):
    lo, hi = lane[side]
    repeat = lane.get("source_repeat" if side == "source" else "repeat", {})
    count = repeat.get("count", 1)
    stride = repeat.get("stride", 0)
    span = hi - lo - (count - 1) * stride
    for i in range(count):
        start = lo + i * stride
        yield range(start, start + span)


def pairs(lane):
    descriptor = lane.get("source_repeat", lane.get("repeat", lane))
    aligned = descriptor.get("aligned", lane["kind"] == "aligned")
    for src in slices(lane, "source"):
        for dst in slices(lane, "dest"):
            if aligned:
                yield from zip(src, dst, strict=True)
            else:
                yield from ((i, j) for i in src for j in dst)
```

[The bus permutation fixture](../../bench/cdc_structural/routes/bit_maps/README.md)
checks the mapping table against simulation and netlist pins.

## Following the RTL path for one mapping

A positive ID `n` refers to `steps[n-1]`. Negative IDs concatenate two
fragments. For ID `-n`, expand `joins[2*(n-1)]` followed by
`joins[2*(n-1)+1]`. The steps start after the launch FF and include the
capture assignment. Check the final name against the receiver.

* `edges[i][3]`, when present, gives the primary path. To follow the
  other example, replace the first occurrence of fragment `edges[i][4]`
  with `edges[i][5]` during expansion. Without these two fields an
  alternate mapping shares the primary steps.
* `more_paths[str(i)]` gives a path ID for the extra mappings in
  `bit_maps[edge_bits[i]].more`. An integer applies to all of them.
  An array gives one ID per entry in the same order. Read these IDs
  directly without the replacement used for the alternate example.
  A missing entry or zero means the steps are unavailable. Earlier
  reports may omit the entire object.

Keep path IDs with the edge even if it shares a bit map with another
FF pair. A path is one structural example. Its presence does not prove
the selected signal changes in a data-hold counterexample.

## Write conditions along a RAM path

A step may include `write_guard` when a required write input selects an
operand. The signal is the one-bit name at the gate, including its instance
path. The value is the required binary level for this write.

```json
{
  "name": "top.make.din",
  "op": "?:",
  "write_guard": {"signal": "top.make.write", "value": 1}
}
```

For `?:` this identifies the true input of the mux. For `|` and `||`
the asserted operand drives the result high independently of the other
operand. Keep the condition with this step of this path. A second memory
can use the same signal under another enable. A held value can also come
from a previous use of the gate. A missing field gives no condition.
This is a structural implication of a write. It does not establish
whether the write occurs.

[The shared-port test](../../bench/cdc_structural/routes/storage/README.md)
checks both FF and pin dependencies under these conditions.

## Indexed read evidence

A path step can include `indexed_read` for a bounded unsigned variable
part-select. The step location points to the RTL expression. Its data
path and index control can share the same description. For example,
`payload[{1'b0,1'b1,addr[0]} -: 2]` on `logic [7:0] payload` has

```json
{
  "direction": "-:",
  "declared": [7, 0],
  "elements": 2,
  "element_bits": 1,
  "index_base": 2,
  "variable_mask": 1,
  "offsets": [1, 2],
  "review_arithmetic": true
}
```

The possible indices are `index_base` OR each subset of `variable_mask`,
in increasing numeric order. For each index, `offsets` gives the low
packed bit of a window of `elements * element_bits` bits, relative to
the selected operand. These offsets can differ from the launch FF
offsets when the signal is sliced or assembled. Here indices 2 and 3
read `[2:1]` and `[3:2]`. On an ascending declaration the offsets can
decrease as indices increase. A tied index bit can occur more than
once, so some mux inputs may never be selected after signals settle.

`review_arithmetic` asks whether index normalization could introduce
additional mux paths. It checks for more varying bits during the
conversion to a low subscript, removal of the declaration's lower
bound and reversal of ascending indices. A down-select includes an
intermediate increment. Inspect the capture D pins in the target
netlist when the flag is true. This advisory changes no severity or
exit status. Neither value guarantees which inputs synthesis retains.
An absent object means the step carries no window evidence.
