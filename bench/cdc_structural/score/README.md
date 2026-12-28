# Structural CDC regression scores

Score one `svlens` binary against fixed asynchronous launch/capture FF
pairs. Python 3.10 or newer and a local binary are enough. From the
repository root, run the same command with each build.

```sh
python3 -B bench/cdc_structural/score/score.py build-release/svlens --json scores.json
python3 -B bench/cdc_structural/score/score.py build-release/svlens --extended-checks > extended.json
python3 -B -m unittest discover -s bench/cdc_structural/score -v
```

Without `--json FILE` the JSON goes to stdout and the summary to stderr.
Each report identifies the binary by filename and SHA256. All runs use
`--strict`. A tool failure, timeout, malformed report or inconsistent
exit count stops the run. Only completed analyses are suitable for comparison.

## Reference

The labels come from the fixture CSVs. The linked instructions reproduce
the underlying simulation or synthesis checks independently of svlens.

* [Counts](../counts/README.md) and [reductions](../reductions/README.md)
  each check 16 pairs using the asynchronous [clock file](../clocks.sdc).
  A live lane is raw. A masked lane permits silence or an INFO exclusion.
* [Tasks](../tasks/README.md) uses the same clocks. The variants cover
  packed inputs, nested and named arguments, outputs, local copies and
  masks. A remote driver of a one-stage reader is raw. Its two-stage
  counterpart expects INFO. A local driver makes the remote pair absent.
  The mask cases score the four first writes. Their two local followers
  are outside this population. A generated writer can add one
  `genblkN` to `top.first` or `top.raw`. Only that scope is normalized.
* [Routes](../routes/README.md) uses the RTL clocks and the original
  generators for wide buses, packed readers and third stages, plus the
  eight fixed bypass pairs. The third-stage suite sets `--sync-stages 3`.
  Both depths flag bus coherency under `Ac_cdc04`. A full third copy
  expects CAUTION and `three_ff`. A partial copy expects VIOLATION and
  `two_ff`. There are no negative examples in this suite.

Raw, mixed and control readers expect `Ac_cdc01` VIOLATION. Clean copies
expect `Ac_cdc01` INFO. A logic input before two stages expects `Ac_cdc02`
CAUTION. An exposed first stage expects `Ac_cdc05` VIOLATION.

## Reading a dataset

Each `datasets` entry counts a pair once per variant. Any `Ac_cdc*`
CAUTION or VIOLATION for that exact pair is an alert. Other rule families
are outside this score. A positive pair missing from a valid report is
an FN. A negative pair with no alert is a TN, even when the expected
INFO evidence is missing.

* `tp`, `fn`, `fp` and `tn` sum to `labels`. Recall is TP/(TP+FN) and
  `fpr` is FP/(FP+TN). An empty denominator gives JSON null.
* `missing` lists FN keys and `extra` lists FP keys. `omitted` lists live
  paths with no row, including clean copies. `alert_as_info` identifies
  missed alerts that received INFO. `missing_info` and `unexpected_info`
  distinguish an unreported copy from an INFO row on an absent path.
* `wrong_rule`, `wrong_category` and `wrong_sync` track exact policy errors
  independently. `wrong_depth` checks the count in the third-stage suite.
  A warning under the wrong rule still counts as an alert.
  `duplicates` identifies repeated pairs and `unexpected` lists pairs
  outside the reference. These lists can overlap. `evidence` maps their
  keys to expected roles and observed category, rule, synchronizer and
  stage count in that order.

Keep the sets separate. The 240 packed reader examples are correlated
variants of one template. These scores measure regression coverage under
the stated policies and provide no estimate of chip-level error rates.
