# Repeatability of FF path evidence

[compare.py](compare.py) checks whether two svlens CDC network exports expose
the same directed FF connections and the same debugging evidence. A match
does not establish correct detection, route completeness or data-hold safety.
Use the same input paths, design, constraints, binary and reporting options
for both runs. Only the output directory should change.

From the repository root, run this small example with Python 3 and svlens.
[order.sv](../routes/order.sv) deliberately produces five violations.
Each svlens invocation should return 5. The comparison should return 0.

```sh
d=bench/cdc_structural/repeat
out=$(mktemp -d)
for run in a b; do
  build/svlens cdc --format html --rtl-context --top top \
    bench/cdc_structural/routes/order.sv -o "$out/$run" -q || test "$?" = 5
done
python3 "$d/compare.py" "$out/a/cdc_report.html" "$out/b/cdc_report.html"
python3 -B -m unittest discover -s "$d" -v
```

To compare the viewer with the standalone graph, add `--network-json`
to one invocation and pass its `cdc_network.json` in place of the HTML file.
The comparison uses the Python standard library. It returns 0 for identical
evidence, 1 for differences and 2 for an input error. Use `--examples 10`
to print up to ten changed pairs in the JSON summary. An example identifies
the source, destination and differing fields.

## Check one report for lost paths

Two identical runs may omit the same evidence. For a large design,
check whether every exported FF edge has a primary path.

```sh
python3 bench/cdc_structural/repeat/compare.py --check-routes cdc_network.json
```

The single-report check also accepts HTML. It returns 1 if any primary
path is missing, if path storage reached its limit or if the export
does not include the path limit flag. Malformed path references return
2. The four counts separate the presence of a primary path from the
partial bit mapping flag.

| Bit mapping flag | Primary path present | No primary path |
| --- | --- | --- |
| Clear | `full` | `missing` |
| Partial | `partial` | `untraced` |

A partial edge with a path can pass this check. The test does not
establish pin accuracy, count omitted FF pairs or certify CDC safety.
Use independent pairs and pin labels for those comparisons.

## What counts as a difference

* Each directed source/destination name pair has a multiset of edges.
  Every edge keeps both complete FF records, including clocks, reset
  metadata, RTL sites and trace issues. This preserves split writers with
  the same name. The node inventory also includes isolated FFs.
* Each edge keeps all flags, its bit map and its ordered primary and
  alternate steps. A step includes signal, operation, control and possible
  roles and RTL location. Repeated steps and duplicate edges count.
  The alternate replaces the first matching prefix in the primary path
  and retains the suffix. A bit-only alternate uses the same steps.
* `more_paths` compares the steps for each additional bit mapping on
  its own edge. A shared path ID and an array of equivalent paths agree.
  Missing steps compare equal to zero references. Losing just one of
  several paths counts as a change.
* Exported IDs, edge order, join grouping and JSON object field order can
  vary freely. The checker compares complete values directly. It expands
  joins iteratively and retains expanded paths only for one pair at a time.
  It never loads the finding list or embedded RTL source excerpts.

`with_route` and `without_route` count edges with and without a primary
example, including partial traces. `added` and `removed` count directed
pairs present on just one side. `changed` counts common pairs that differ.
The `changes` counters can overlap. `route_gained` or `route_lost` means
more or fewer edges for a common pair carry examples. The global
`path_limited` flag and the node inventory are checked separately.

Only network data is compared. Differences confined to
finding text, waivers, data-hold assessments or presentation are outside
this test. If two FFs share all exported metadata, the check can distinguish
only the multiplicity and evidence of their displayed edges.
