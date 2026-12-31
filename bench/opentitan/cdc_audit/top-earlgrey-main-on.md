# Earlgrey with the main clock running

The [optional SGDC](top-earlgrey-main-on.sgdc) asks how much of the PLIC
capture logic svlens can classify after the main clock gate has opened.
Keep the declarations-only run for comparison.

On OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`, the PLIC uses
`clk_main_secure` and `rst_sys_n[1]` (`top_earlgrey.sv` lines 2099–2112).
The experiment assumes the synchronized main gate enable is already high
before system reset and stays high (`clkmgr.sv` lines 299–306 and 392).
It models the reset after the scan mux as asserted low during reset and
high throughout operation (`rstmgr.sv` lines 390–412). This bypasses the
reset generator. It leaves data, software controls and clock ratios free.
Exclude cold start, sleep, clock transitions and scan from interpretation.

From the repo root, prepare the [pinned filelist](../README.md) and run
both cases with one Release binary. Exit 254 is expected for these findings.

```bash
set -eu
audit=bench/opentitan/cdc_audit
out=build/earlgrey-main-on
for mode in declared main-on; do
    opts=()
    if [ "$mode" = main-on ]; then
        opts+=(--sgdc "$audit/top-earlgrey-main-on.sgdc")
    fi
    rc=0
    build-release/svlens cdc --single-unit --top top_earlgrey \
        -F bench/opentitan/filelists/top_earlgrey.f --format json -q \
        -o "$out/$mode" --declare "$audit/top-earlgrey-declarations.yaml" \
        "${opts[@]}" || rc=$?
    test "$rc" -eq 254
done
python3 bench/opentitan/hold_diff.py "$out/declared/cdc_report.json" \
    "$out/main-on/cdc_report.json" --csv "$out/diff.csv"
```

The reference run with svlens `a625be6` kept all 2,799 endpoint pairs.
Of the 2,345 unproven pairs, 116 changed to `direct` at
`u_rv_plic.u_gateway.src_q`, leaving 2,229 unproven. Removing either
the gate assumption or the reset declaration kept those 116 unproven.
The other 12 pairs at `src_q` stayed unproven.

`rv_plic_gateway.sv` lines 27–30 copy `src_i` each active cycle.
`direct` describes that assignment. It proves neither timing nor CDC
safety. The 114 INFO and two VIOLATION categories on those 116 pairs
were unchanged. Keep the SGDC with the report to retain the assumptions.
