# CDC register network in HTML

The `network-data` JSON script in `cdc_report.html` records dependencies
between FFs, including same-clock pairs without a crossing diagnostic. Use
the node indices for identity. Distinct register nodes can share a name.

For index `i`, `edges[i]` starts with launch node, capture node and flags.
The remaining values, if present, refer to representative RTL paths.
Flag 16 denotes control only and 32 denotes both data and control. Flag
64 marks a partial trace for this pair. Missing dependencies in a partial
trace cannot be counted as absent.

## Reading bit mappings

Use `edge_bits[i]` as an index into `bit_maps`. A null index means that
no mapping was exported. Multiple edges can share a mapping.

* `primary` and optional `alternate` describe the examples. Two paths
  can have the same mapping. An edge can also retain a mapping without
  an ordered path.
* `more`, when present, contains the rest of the retained ranges. These
  have no individual RTL path attached.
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

For example, this reads all recorded mappings for an edge in a decoded
network. Check the trace flag separately before inferring completeness.

```python
def mappings(network, i):
    key = network["edge_bits"][i]
    if key is None:
        return None
    item = network["bit_maps"][key]
    rows = [item[k] for k in ("primary", "alternate") if k in item]
    rows.extend(item.get("more", []))
    return rows if len(rows) == item["count"] else None
```

[The bus permutation fixture](../../bench/cdc_structural/routes/bit_maps/README.md)
checks the mapping table against simulation and netlist pins.
