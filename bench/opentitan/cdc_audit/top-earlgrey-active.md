# Earlgrey while sleep entry is disabled

Use [this profile](top-earlgrey-active.sgdc) only for a steady active
interval. Keep the [main-clock run](top-earlgrey-main-on.md) and the
declarations-only run to review transitions. An actual sleep request
can open the retention registers.

The profile adds one condition to the main-clock experiment.
`pwrmgr_aon_low_power` stays low throughout the interval.
`pwrmgr_fsm.sv` lines 265–293 clear this signal during ROM check and
keep it low in Active. `top_earlgrey.sv` lines 1741 and 1912 connect it
to `u_pinmux_aon.sleep_en_i`. The pinmux requires a rising sleep request
to capture data. The profile leaves software settings and pad data free.

After running the [main-clock commands](top-earlgrey-main-on.md), use
the same binary and output directory.

```bash
set -eu
audit=bench/opentitan/cdc_audit
out=build/earlgrey-main-on
rc=0
build-release/svlens cdc --single-unit --top top_earlgrey \
    -F bench/opentitan/filelists/top_earlgrey.f --format json -q \
    -o "$out/active" --declare "$audit/top-earlgrey-declarations.yaml" \
    --sgdc "$audit/top-earlgrey-active.sgdc" || rc=$?
test "$rc" -eq 254
python3 bench/opentitan/hold_diff.py "$out/main-on/cdc_report.json" \
    "$out/active/cdc_report.json" --csv "$out/active.csv"
```

At svlens `a625be6` both runs retained all 172,220 crossing endpoints
with multiplicities and all 2,799 payload pairs. Unproven pairs fell
from 2,229 to 2,139. The 90 changes were confined to MIO data (56),
DIO data (27) and DIO output enable (7). Each changed from VIOLATION
to INFO with a conditional `no_path`. The 148 direct captures stayed
unchanged. Applying only the low-power assumption gave the same 90
exclusions relative to the declarations-only run.

The [independent Yosys test](../hold_active/README.md) checks the write
condition and produces a sleep-entry counterexample. These results
establish neither whole-chip timing safety nor a false-positive rate.
