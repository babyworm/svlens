# Ibex one-edge instruction guards

Use the [pinned OpenTitan checkout and filelist](../README.md), Python
3.10+ and Yosys with Slang. The reference was tested with Yosys 0.72+34.
Run from the repository root.

```sh
python3 -B bench/opentitan/hold_ibex_guard/test_guard.py
python3 -B bench/opentitan/hold_ibex_guard/guard.py --output build/ibex-guard \
    --report bench/opentitan/results/top_earlgrey/cdc/cdc_report.json
```

Omit `--report` to generate the independent reference only. Keep the
upstream lowRISC OpenTitan and Ibex licenses and attribution with any
redistributed netlist. The generated decoder contains upstream logic.

## Population

We chose the sender banks after investigating unresolved cases. For each
of the two OTP partition 2 banks and the LC sender, the extractor enumerates
every full named async-load FF bank in Ibex `cs_registers_i` and the dummy
instruction seed FF directly from flattened RTL. It checks the source
hashes in `sources.sha256`, FF shapes, guard logic and expected population.
All 198 bank pairs are written to `endpoints.csv` before reading a report.

| Proof | Pairs | Interpretation |
| --- | ---: | --- |
| blocked | 180 | The structural route cannot affect D at this edge. |
| absent | 12 | No structural route was found from these sources. |
| open | 6 | The multiply and divide counters need further analysis. |

`structural` records potential dependence using conservative input support.
`controls` names the final gates and `width` counts destination bits.
Optional `observations.csv` preserves every pair. A missing structural pair
is a `miss` even when blocked. An absent route without a report is
`absent`. More than one matching crossing is `ambiguous`. The remaining
rows distinguish a matching informational Ac_cdc01 exclusion from other
reported results. These counts cannot estimate whole-chip detection rates.

## Proof boundary

The top-level support walk checks all D bits, clocks and asynchronous
loads. It requires every relevant D route to pass through `stall_mem`
and a listed final control, with no source support on clock or reset.
All other FF state and pre-edge memory contents are shared at one fixed
active edge outside reset. The walk rejects transparent memory reads,
asynchronous writes to the observed memory and unknown collision results.

The extractor checks the stall equation in `ibex_id_stage.sv` and the
masking factors in that file and `ibex_core.sv`. The [miter](miter.sv)
uses the original decoder with 75 free shared inputs. Two copies may see
different arrivals at `lsu_req_done_i`. A stall difference requires a
valid instruction and an LSU request. For such a difference, SAT allows
independent downstream completion and readiness values and proves both
the CSR write and instruction-wait signals agree. Without a stall
difference, the support check excludes any bypass.

[The proof script](guard.ys) also requires witnesses for differing stalls,
enabled CSR access and overlap with each multiply/divide control in this
abstraction. The test rewires CSR access to the LSU request and demands a
counterexample. Overlap alone establishes no reachable counter change.
The reference makes no claims about later cycles, physical timing,
metastability or whether the actual clock gates permit a particular edge.
