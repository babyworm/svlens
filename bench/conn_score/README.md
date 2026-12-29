# Fixed connectivity scorecard

Run from the repository root with Python 3.10 or later and the svlens executable. The scorer uses only the Python standard library.

```sh
python3 -B bench/conn_score/score.py /path/to/svlens --json results.json
python3 -B bench/conn_score/test_score.py
```

Omit `--json FILE` to send JSON to stdout and the summary to stderr. Each run uses 19 fresh reports, eight original invocations and eleven array configurations. A failed run or inconsistent exit count stops scoring. A valid report with no findings still counts every positive as missed.

The original five datasets keep their populations and evidence checks. Their `check_oracle.py` scripts recheck fixed RTL labels with Yosys or Icarus. Generated sweeps, repaired variants and external designs are excluded throughout.

| Dataset | Detection unit | Positive | Control | Evidence checked on hits |
| --- | --- | ---: | ---: | --- |
| [width](../conn_width/) | Consumer input with `WIDTH_MISMATCH` | 24 | 24 | Producer, lost range, conversion and surviving lane map |
| [multidriver](../conn_multidriver/) | Wire with `MULTIPLE_DRIVERS` | 12 | 7 | Overlap, two driver locations on the named wire and intersecting ranges |
| [undriven](../conn_undriven/) | Receiver with `UNDRIVEN_INPUT` | 12 | 8 | Exact receiver gap list with no claimed direct origin |
| [reduction](../conn_reduction/) | Source bit influencing a scalar pin | 60 | 60 | Approximate edge, source width and destination bit |
| [open](../conn_open/) | Child output with `DANGLING_OUTPUT` | 23 | 11 | Declaration, open kind and original spelling when available |

Each section reports unique `tp`, `fp`, `fn` and `tn` within its own fixed label set. `missing` lists missed positives and `extra` lists flagged controls. `unexpected` lists out-of-set subjects and `duplicates` lists repeated predictions. Neither changes the denominator. Only the named rule is scored for each issue dataset. Reduction compares all 8 byte bits and 2 configuration bits at each of 12 receivers. No combined rate is defined.

`evidence.exact / evidence.checked` counts correctly documented hits over true positives. Duplicate or incorrect evidence appears in `evidence.wrong` even when detection succeeded. Severity must be ERROR except for open pins, which use WARN. The pasted identifier in `macro_pins.u_pasted.busy` has no unique spelling, so its correct diagnostic retains the declaration and omits the open site. A value of 0/0 means no hits were available to check.

## Array populations

For each design the scorer crosses the labeled producers and receivers. It ignores edges outside this directed set, including reverse edges. Each loop mode is a separate design. A path counts once even when its bit mapping needs several disjoint rows.

| Path set | Producers × receivers | Present | Absent | Expected bit correspondences |
| --- | ---: | ---: | ---: | ---: |
| [array_pairs](../conn_arrays/labels.json) | 12 × 8 | 12 | 84 | 48 |
| [direction_pairs](../conn_arrays/directions/labels.json) | 5 × 7 | 14 | 21 | 60 |
| [loop_pairs](../conn_arrays/loops/labels.csv) | 2 × 1 × 9 modes | 9 | 9 | 72 |
| loop_selectors | 1 × 1 × 9 modes | 2 | 7 | 12 |

`array_gaps`, `direction_gaps` and `loop_gaps` score `UNDRIVEN_INPUT` per labeled receiver. They have 4/4, 1/6 and 2/7 positives/controls respectively. Evidence checks ERROR severity and the exact missing bits. Upstream origins have no labels. `array_drivers` scores `MULTIPLE_DRIVERS` on four contested wires and four controls using the same overlap and site tests as packed wires.

### Reading the bit scores

Endpoint detection accepts a reported pair even when bit details are unavailable. For data paths, `evidence.exact` requires the full set of correctly classified mappings. The loop labels describe possible sources. Both mux arms are approximate, an unconditional copy is direct, and an unwritten word has no source. The scorer does not infer mux polarity from the connection graph.

`bits.matched` counts distinct expected bit pairs reported explicitly. Precision divides matches by distinct valid claims and is null when no mappings were supplied. `bits.missing` includes all expected correspondences without explicit evidence. `extra` lists incorrect assignments, `wrong_kind` separates wrong direct/approximate classifications, and `duplicates` catches repeated bits within or across rows. `invalid` and `unavailable` list malformed and absent ranges by port pair. Neither supplies bit evidence.

`loop_selectors` checks the approximate dependency from `top.s.q` to `top.r.d` in `choose` and `equal_low`. Optional `selector_bits` records all eight destination bits in the first case and only bits 4–7 in the second. An omitted `source_bit` is unambiguous for this scalar. Positional data ranges cannot substitute for selector metadata. An older report can have both selector hits and zero documented bits.

The independent oracles are [four-state simulation](../conn_arrays/check_oracle.py), [opposite-direction netlist checks](../conn_arrays/directions/check_oracle.py) and [unrolled loop checks](../conn_arrays/loops/check_loops.py). The [direction notes](../conn_arrays/directions/README.md) explain why those labels use Yosys with Slang separately from Icarus.

These are targeted regression fixtures with injected defects and deliberate controls. Their scores cannot estimate a production design's false-positive rate.

`prefix_pairs` covers eight [ordered update circuits](../conn_reduction/README.md#prefix-logic-with-blocking-updates).
All 16 directed bit pairs are checked per mode. The 68 dependencies include
an overwritten lane whose old value can still affect another lane. The 60
controls include cancellations that a read-set union would miss.
