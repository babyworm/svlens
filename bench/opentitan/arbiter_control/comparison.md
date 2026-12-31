# Comparing request FIFO storage pins

[compare_storage.py](compare_storage.py) runs an ordinary svlens executable on the [same 19-socket cut](README.md) as the independent checker. The 13 buffered sockets contribute two mask Q bits and 212 request storage D bits each. The score counts **5,512 individual pin pairs**. Of these, 5,460 reach payload bits. The 52 negative controls end at the two spare offsets, 0 and 106.

## Replay

Run here with Python 3.10 or later. The unit tests are self-contained. The comparison needs the pinned OpenTitan checkout at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. To verify the labels independently, run [check_control.py](README.md) with Yosys and Slang.

```sh
python3 -B test_storage.py
python3 -B compare_storage.py --checkout /path/to/opentitan --svlens /path/to/svlens --graph-only --strict
python3 -B compare_storage.py --checkout /path/to/opentitan --svlens /path/to/svlens --strict
```

The CLI prints JSON. `extra` and `missing` list each pin as `[socket, mask bit, storage bit]`. With `--strict`, any extra or missing pin exits 1. An unreadable or incomplete comparison exits 2. The Python API provides `compare(checkout, svlens)` and `score(report, network)` for decoded CDC JSON and the HTML `network-data` object.

## Independent graph and RDC checks

Add `--network-json` to either check to read `cdc_network.json` directly.
The Python option is `compare(checkout, svlens, network_json=True)`.
The default reads the graph embedded in the HTML report for older builds.

`--graph-only` runs ordinary CDC analysis, reads the
[register network](../../../docs/schema/cdc_network.md) and decodes every
retained control range. A pair of equally wide spans with `aligned` set
contributes only corresponding positions. The checker rejects missing
mappings, unknown roles, out-of-range offsets and partial edges. It does
not read reset warnings or require their wording. Use `score(None, network)`
to repeat this check on an existing report.

By default the comparison also enables extended checks and verifies the
`Rdc_crossing` rationale for the 13 buffered sockets. Each mask FF has
one asynchronous reset and the storage FFs have none. The RDC and graph
ranges must agree. On older reports containing only examples, the checker
uses the complete text and rejects ambiguous equal-width intervals unless
all possible pins have independent coverage. The network-only comparison
rejects these older reports when any range is missing.

Both modes returned 5,460 true positives, 52 true negatives and zero
errors with the new export. A route from both mask bits to the full 212-bit register adds four spare pairs per socket. Across 13 sockets this gives 5,460 TP, 52 FP, 0 FN and 0 TN. Excluding both spare offsets while preserving the payload gives 5,460 TP, 0 FP, 0 FN and 52 TN. These are local control-pin counts. Reset warning validity and whole-chip CDC accuracy require separate evaluation.
