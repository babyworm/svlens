# Earlgrey reset assumptions

Keep the declarations-only run. Test the following two intervals separately
on OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
Neither interval checks reset assertion, release or clock transitions.

* [Active with flash out of reset](top-earlgrey-active-flash.sgdc) adds
  two inactive reset pins to the [active mode](top-earlgrey-active.md).
  Both pins use `rst_lc_n[Domain0Sel]` in `top_earlgrey.sv` lines 1037–1039
  and 2093–2095. This experiment lets the PLIC observe a system reset while
  the lifecycle reset remains released.
* [After reset](top-earlgrey-after-reset.sgdc) fixes those two pins and
  the key manager reset high. It leaves the main gate and sleep input free.
  The key manager and PLIC share `rst_sys_n[Domain0Sel]` at lines 2244–2246
  and 2111–2112. Holding that pin inactive conflicts with modeling its
  assertion during system reset. Do not concatenate the files or add their
  exclusions together.

These are explicit local assumptions at the input pins of the named
instances. Check them against the intended environment. A closed data
path at one edge provides no proof of stability across a transfer.
The [KMAC state experiment](../hold_keymgr_guard/README.md) shows how
independent observations of control state can reopen the path.

## Reproduce

Prepare the [filelist](../README.md) and run the
[declarations-only control](top-earlgrey-main-on.md) first. Use the
same binary for every run. Execute this in Bash from the repository root.

```bash
set -eu
audit=bench/opentitan/cdc_audit
out=build/earlgrey-main-on
for mode in active-flash after-reset; do
    rc=0
    build-release/svlens cdc --single-unit --top top_earlgrey \
        -F bench/opentitan/filelists/top_earlgrey.f --format json -q \
        -o "$out/$mode" --declare "$audit/top-earlgrey-declarations.yaml" \
        --sgdc "$audit/top-earlgrey-$mode.sgdc" || rc=$?
    test "$rc" -eq 254
    python3 bench/opentitan/hold_diff.py "$out/declared/cdc_report.json" \
        "$out/$mode/cdc_report.json" --csv "$out/$mode.csv" --require-same-pairs
done
```

Check stderr for rejected constraints. Check `clock_case_analysis`,
`sgdc_reset_declarations` and the individual `hold_check.assumptions`
in JSON. A direct copy without a load condition has no hold record.
