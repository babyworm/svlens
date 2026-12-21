# OpenTitan CDC audit, 2026-12-21

The pinned design is lowRISC OpenTitan ed044fc9760bdf9fc075d0015ba1db07fa075355
(earlgrey_silver_release_v5). The reference checker is svlens 9ec3834 in
Release mode. The default run uses no SDC. Use the filelist from the
[parent benchmark](../README.md) and a current Release build.

```bash
set -eu
audit=bench/opentitan/cdc_audit
out=build/earlgrey-review
for mode in base declared; do
    opts=()
    if [ "$mode" = declared ]; then
        opts+=(--declare "$audit/top-earlgrey-declarations.yaml")
    fi
    rc=0
    build/svlens cdc --single-unit -F bench/opentitan/filelists/top_earlgrey.f \
        --top top_earlgrey --format json -o "$out/$mode" "${opts[@]}" || rc=$?
    test "$rc" -eq 254
done
python3 "$audit/audit.py" "$out/base/cdc_report.json" "$out/declared/cdc_report.json" "$out/review"
```

This replays a fixed audit against an expected population. It rejects drift in
counts or sampled endpoints. Inspect the RTL again before reusing labels after
a design or rule change. Each JSON input is about 250 MB.

## What the sample measures

Of 3,132 unsuppressed VIOLATION rows from 889 sources, **11 of 100 sampled
rows** were judged spurious in the functional RTL. The 95% Wilson interval
for the fraction labelled FP is 6.3–18.6%. The denominator is reported
crossings. A conventional false-positive rate would need a population of
known negative cases. The effect of human judgement is outside this interval.

* FP (11) means an infeasible dependency, wrong bit, register boundary or
  related functional clock pair. Half-cycle timing and scan modes remain open.
* REVIEW (64) means a plausible data or control crossing that merits a check.
  This includes documented stability assumptions. A review is not a defect.
* UNKNOWN (25) means an unresolved route, bit mapping or operating mode.
  Assigning all unknowns to FP would give 36 of these 100. This is a sensitivity
  check on the sample only.

The unit is a row, so high fanout sources have proportionately more weight.
Rank distinct (source, destination) pairs by SHA-256 of UTF-8 seed
`svlens-20261221`, NUL, source, NUL, destination. Take the lowest 100
without replacement. [sample.tsv](sample.tsv) gives RTL evidence for each
judgment. IDs locate the original report only. This is an AI-assisted RTL
review without independent owner adjudication. The earlier 91.9% estimate
used stratification on 10,045 rows and different criteria. Do not infer an
improvement in precision from the difference.

## Declarations and residuals

The [supplied example](top-earlgrey-declarations.yaml) contains ten experimental
assumptions including broad interrupt and register patterns. Its owner labels
carry no sign-off authority. Before adopting a declaration, verify every sink
and exception, including OTP updates, software writes, interrupt pulse widths,
DFT and reset. 2,592 violations and 138 cautions become INFO. The matched
sample includes 59 REVIEW, 19 UNKNOWN and 7 FP rows. An assumption can
therefore hide a useful review.

All **540** residual violations are asynchronous Ac_cdc01 with no recognized
synchronizer, from 231 sources. USB supplies 93, SPI device 83, system reset
83, pinmux 43, lifecycle 42 and SPI host 0 another 42. The largest destination
is pinmux (139). Of 540, 515 have combinational hints, 240 mention conditional
wide capture and 183 involve independent destinations. Hints overlap.
`residual.tsv` gives every pair, domain, IP and secondary hint.
`summary.json` gives the full counts. `candidates.yaml.txt` groups existing
quasi-static suggestions by source. Every line is commented and reasons are
empty. Never turn these into declarations without reviewing the capture windows.

## CAUTION policy

Baseline 2,187 consists of 1,501 divided, 618 asynchronous, 66 port-boundary
and 2 unclassified. The example leaves 2,049, changing only asynchronous
(480). The 66 ports belong to CAUTION. Review their external timing contracts.

* Send `timing.tsv` to static timing analysis (STA). Of 1,501 rows, 677 go
  from IO div4 peripheral to IO peripheral and 677 to IO div2 peripheral.
  Record master waveform, edge, phase and mode. Check the gate enables,
  both setup and hold, exact exception endpoints and start/end references.
  Retain CAUTION even with a declared phase or multicycle count. A conflicting
  or single-sided exception requires review before use. The audit prioritizes
  exceptions without changing the checker's verdict. No MCPs in this run.
* The optional generated-clock SDC is a different experiment. It produced
  6,835 violations and 2,183 cautions on 9ec3834. All 3,703 extra violations
  came from u_xbar_main.u_asf_29.reqfifo.g_storage_mux.storage. Verifying
  each declared unit copy against RTL gates now restores those storage
  paths to INFO (2,207 IO_DIV4_PERI_CLK, 1,496 IO_DIV4_POWERUP_CLK).
  The generated run now has 3,132 violations and 2,183 cautions.
  Explicit conflicting relationships and unsupported phase options
  prevent this extension.
* The FIFO pointer and divided sets overlap on 8 rows. `joins.tsv` lists
  81 prior pointer cautions plus 12 added joins. To reproduce the control,
  rebuild 9ec3834 with only src/cdc/reconvergence.cpp from e5c6856. The
  control had 2,175 cautions. Set subtraction on endpoints adds exactly
  [these 12](added.tsv) and removes none. Eleven are pointers, so the
  current pointer total is 92 (63 write and 29 read). All 93 joins remain
  open. Fourteen require bit mapping before any conclusion.
* In 33 ADC paths, the synchronized channel condition and FIFO controls feed
  the pulse toggle at different depths (2 and 3). Check configuration
  stability and event spacing at prim_pulse_sync.sv lines 25–31.
* The 11 new system reset paths join the AON timer response FIFO write
  pointer and a local synchronized read pointer at the write enable
  (depths 4 and 3). Check TL backpressure and full handling in
  prim_fifo_async.sv lines 53–64, 117–131 and 170. Check for lost writes
  where wready is open, as in sysrst_ctrl_comboact.sv lines 74–99.
* The remaining new path joins flash RMA and KMAC acknowledge controls
  at the LC request FSM (depths 3 and 2). Check ordering and independent
  reset release in prim_sync_reqack.sv lines 72–101 and 153–156. Depth
  is a graph property. It does not measure elapsed cycles.

## Optional phase review

Pass `--phases FILE` to audit.py for one operating mode at a time. Use a
tab-separated header `source_domain`, `dest_domain`, `offset_ps`, `reason`.
Use exact directed domain names from timing.tsv. Give the phase of the
reference capture edge minus the reference launch edge in signed integer
picoseconds, and identify the mode, edges, waveform and source in the reason.
Duplicate pairs, unknown pairs, empty reasons and malformed offsets fail.
The offset is recorded once per matching row. A single reference offset
cannot describe every edge of divided clocks. A conflicting or unpaired MCP
takes priority in the review instructions. This optional file is consumed
only by the audit script. It has no effect on svlens severity or exit codes.
