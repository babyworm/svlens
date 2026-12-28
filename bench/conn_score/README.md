# Fixed connectivity scorecard

Run from the repository root with Python 3 and the svlens executable. The scorer uses only the Python standard library.

```sh
python3 -B bench/conn_score/score.py /path/to/svlens --json results.json
python3 -B bench/conn_score/test_score.py
```

Omit `--json FILE` to send JSON to stdout and the summary to stderr. Each run uses fresh temporary reports for eight tops. A failed run or inconsistent exit count stops scoring. A valid report with no findings still counts every positive as missed.

The five adjacent datasets supply their own RTL and independent `labels.json` files. Their `check_oracle.py` scripts can separately recheck the labels with Yosys or Icarus. The scorer excludes generated sweeps, repaired variants and external designs.

| Dataset | Detection unit | Positive | Control | Evidence checked on hits |
| --- | --- | ---: | ---: | --- |
| [width](../conn_width/) | Consumer input with `WIDTH_MISMATCH` | 24 | 24 | Producer, lost range, conversion and surviving lane map |
| [multidriver](../conn_multidriver/) | Wire with `MULTIPLE_DRIVERS` | 12 | 7 | Overlap, two driver locations on the named wire and intersecting ranges |
| [undriven](../conn_undriven/) | Receiver with `UNDRIVEN_INPUT` | 12 | 8 | Exact receiver gap list with no claimed direct origin |
| [reduction](../conn_reduction/) | Source bit influencing a scalar pin | 60 | 60 | Approximate edge, source width and destination bit |
| [open](../conn_open/) | Child output with `DANGLING_OUTPUT` | 23 | 11 | Declaration, open kind and original spelling when available |

Each section reports unique `tp`, `fp`, `fn` and `tn` within its own fixed label set. `missing` lists missed positives and `extra` lists flagged controls. `unexpected` lists out-of-set subjects and `duplicates` lists repeated predictions. Neither changes the denominator. Only the named rule is scored for each issue dataset. Reduction compares all 8 byte bits and 2 configuration bits at each of 12 receivers. No combined rate is defined.

`evidence.exact / evidence.checked` counts correctly documented hits over true positives. Duplicate or incorrect evidence appears in `evidence.wrong` even when detection succeeded. Severity must be ERROR except for open pins, which use WARN. The pasted identifier in `macro_pins.u_pasted.busy` has no unique spelling, so its correct diagnostic retains the declaration and omits the open site. A value of 0/0 means no hits were available to check.

These are targeted regression fixtures with injected defects and deliberate controls. Their scores cannot estimate a production design's false-positive rate.
