# Earlgrey with peripheral registers idle

Use [this optional SGDC profile](top-earlgrey-csr-idle.sgdc) to check a
fixed operating interval on OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
It extends [active operation with flash out of reset](top-earlgrey-reset-modes.md).
Keep the declarations-only result as the control.

* At the SPI Device, USB Device, SPI Host 0, pinmux and power manager
  register blocks, hold software write enable low and reset inactive.
  The local `reg_we` is the write pulse from the register adapter.
  Hardware updates, read side effects and the data values remain free.
* At OTP partition 2 (HW_CFG), hold local reset inactive and the 12
  controller bits in IdleSt. See `otp_ctrl_part_buf.sv` lines 125–146
  and 667–688. Neither the buffer write enable nor either payload has
  a case assignment. A consistency check can end this interval.
* The main-clock experiment models the PLIC system reset at its own
  boundary. These local conditions apply to the modeled intervals.
  They do not demonstrate a legal whole-chip boot sequence, a firmware
  contract, stability across mode transitions or physical timing.

## Replay

Prepare the [pinned filelist](../README.md) and use a Release build
with Yosys and the Slang plugin on PATH. Run from the repository root
in Bash. Exit 254 reflects the remaining findings.

```bash
set -eu
b=bench/opentitan
audit=$b/cdc_audit
out=build/earlgrey-csr-idle
mkdir -p "$out"
for mode in declared csr-idle; do
    opts=()
    if [ "$mode" = csr-idle ]; then
        opts+=(--sgdc "$audit/top-earlgrey-csr-idle.sgdc")
    fi
    rc=0
    build-release/svlens cdc --single-unit --top top_earlgrey \
        -F "$b/filelists/top_earlgrey.f" --format json -q \
        -o "$out/$mode" --declare "$audit/top-earlgrey-declarations.yaml" \
        "${opts[@]}" || rc=$?
    test "$rc" -eq 254
done
python3 "$b/hold_diff.py" "$out/declared/cdc_report.json" \
    "$out/csr-idle/cdc_report.json" --require-same-pairs --csv "$out/diff.csv"
python3 "$b/hold_csr_idle/idle.py" --output "$out/csr"
python3 "$b/hold_otp_idle/otp_idle.py" --output "$out/otp"
python3 "$b/hold_csr_idle/compare.py" "$out/diff.csv" \
    "$out/csr/csr_idle.csv" "$out/otp/otp_idle.csv"
```

Check stderr for rejected constraints. Retain the SGDC file with
`clock_case_analysis`, `sgdc_reset_declarations` and the individual
`hold_check.assumptions`. A `source_invariant` finding preserves the
original structural category even when the receiver cannot be modeled.

## Independent checks

The [CSR extractor](../hold_csr_idle/README.md) starts with 597 register
banks, independently of the svlens report. Of these, 462 are sources of
778 previously unproven pairs. The remaining 135 banks fall outside this
comparison. The [OTP extractor](../hold_otp_idle/README.md) checks two more
banks, each feeding 101 pairs. Multiple pairs can share one source proof.

| Source | Held pairs | Pairs with hardware update witnesses |
| --- | ---: | ---: |
| SPI Device | 483 | 15 |
| USB Device | 279 | 1 |
| OTP HW_CFG | 202 | 0 |

A hardware update witness leaves the transfer open. Confirm capture
timing and reachability before reporting a defect. The 80 additional
invariant pairs from pinmux, SPI Host 0 and the power manager have no
independent label in this sample. Use the [independent path
inventory](../README.md) to review missing paths separately.
