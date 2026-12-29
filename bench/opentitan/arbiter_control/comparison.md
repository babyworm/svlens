# Comparing request FIFO storage pins

[compare_storage.py](compare_storage.py) runs an ordinary svlens executable on the [same 19-socket cut](README.md) as the independent checker. The 13 buffered sockets contribute two mask Q bits and 212 request storage D bits each. The score counts **5,512 individual pin pairs**. Of these, 5,460 reach payload bits. The 52 negative controls end at the two spare offsets, 0 and 106.

## Replay

Run here with Python 3.10 or later. The unit tests are self-contained. The comparison needs the pinned OpenTitan checkout at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. To verify the labels independently, run [check_control.py](README.md) with Yosys and Slang.

```sh
python3 -B test_storage.py
python3 -B compare_storage.py --checkout /path/to/opentitan --svlens /path/to/svlens --strict
```

The CLI prints JSON. `extra` and `missing` list each pin as `[socket, mask bit, storage bit]`. With `--strict`, any extra or missing pin exits 1. An unreadable or incomplete comparison exits 2. The Python API provides `compare(checkout, svlens)` and `score(report, network)` for decoded CDC JSON and the HTML `network-data` object.

## Why extended checks are needed

The single-clock cut uses `cdc --extended-checks --format all`. Every mask bit has one asynchronous reset. The storage FFs have none. For this specific boundary, [reset analysis](../../../src/cdc/reset_rules.cpp) prints every control interval in one `Rdc_crossing` rationale per socket. The HTML graph supplies the route count, role and examples. The checker requires agreement, rejects partial evidence and merges overlapping intervals before counting. The rationale is human-readable text, so a format change can invalidate the comparison.

The text cannot distinguish aligned lanes from all-to-all dependencies
for equal multi-bit widths. The checker skips those ranges and refuses to
score if any possible pin lacks independent coverage from another range.

A route from both mask bits to the full 212-bit register adds four spare pairs per socket. Across 13 sockets this gives 5,460 TP, 52 FP, 0 FN and 0 TN. Excluding both spare offsets while preserving the payload gives 5,460 TP, 0 FP, 0 FN and 52 TN. These are local control-pin counts. Reset warning validity and whole-chip CDC accuracy require separate evaluation.
