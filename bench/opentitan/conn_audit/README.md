# OpenTitan connection and warning audit, 2026-12-22

All **8,464** warnings in the default `top_earlgrey` run matched explicit
open output ports in the elaborated RTL. There were **0 contradictions**
and **0 unresolved** for the structural claim that the output is unconnected.
The Release replay uses the synthesis filelist for
[OpenTitan `ed044fc9`](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355)
(`earlgrey_silver_release_v5`).

## Open output warnings

- `issues[]` contained 8,464 unique `DANGLING_OUTPUT` warnings, no errors,
  and no waivers. The exit status was 254 because svlens caps the count.
- A separate slang visitor matched each full hierarchical port path to an
  output declaration and explicit `.port()` syntax at the instance.
  Every match also passed a raw RTL line check. The 8,464 paths map to
  5,637 distinct file and line pairs because instances can repeat.
  The visitor shares the slang front end with svlens and uses no svlens
  connection extraction or warning logic.
- A manual check of the first 20 ranked warnings against the output
  declarations and surrounding port maps confirmed all 20. Rank is ascending
  SHA-256 of
  `svlens-conn-issues-v1:` followed by the full port path. The checker
  rejects a changed population and prints the 20 paths and source locations.

An explicit open can be deliberate or a design mistake. Defect-level
false positives and missed defects remain unknown without independent
design-intent labels. No other warning class occurred in this run.

## Connection populations

The [stratified sample](../golden/top_earlgrey_connection_sample.yaml)
selects five rows per combination of kind and range presence. Fourteen
labels survived range compaction and the new dependency paths. The six
new rows were traced back to RTL. All twenty have structural support.
One new source, the disabled Ibex branch predictor's mispredict flag,
is constant low. This sample cannot estimate functional reachability.

| Extraction stage | Rows | Direct | Approximate | Bit-flow gaps |
| --- | ---: | ---: | ---: | ---: |
| Original warning audit (`9ec3834`) | 158,313 | 73,971 | 84,342 | 25,247 |
| ROM address lanes restored | 158,323 | 73,972 | 84,351 | 25,247 |
| Repeated operands | 167,888 | 73,972 | 93,916 | 25,173 |
| Bitwise complement | 171,813 | 73,972 | 97,841 | 25,064 |
| Including transformed port inputs | 171,862 | 73,972 | 97,890 | 25,064 |
| Conditional port arguments | 171,876 | 73,972 | 97,904 | 25,064 |
| Selector and carry paths, compacted ranges | 189,904 | 73,972 | 115,932 | 24,959 |

The current population has 71,433 ranged and 2,539 unranged direct rows,
and 107,988 ranged and 7,944 unranged approximate rows. The 8,464 warning
paths stayed the same. A bit-flow gap counts an assignment whose positions
could not be fully mapped. Several connections can depend on one assignment.

Compared with the 158,323-row report, the 171,876-row replay added 13,554 unique
approximate rows and removed one coarse row for the same KeyMgr port pair
now covered by 800 bit positions. The additions break down as follows.

- Repetition added 9,566 rows by destination. KeyMgr gained 4,384, OTBN
  2,811, Ibex 1,389, KMAC 768, pinmux 134 and AES 80.
- Complement added 3,925 rows across 439 endpoint pairs. Of these, 3,463
  reach pinmux, including 3,384 at `u_pinmux_strap_sampling.oe_core_i`.
  Dynamic output selection in `pinmux.sv:330-340` accounts for many possible
  routes. The rows do not establish which selections occur in operation.

- Transformed port inputs added 49 ranged candidates. These include
  inverted write data in `prim_subreg_shadow.sv:96` (28), inverted clocks
  through `prim_generic_clock_inv.sv:18` (18) and the transmit data in
  `usbdev_iomux.sv:133` (3). Operational reachability is unverified.

- Conditional inputs added 14 approximate paths across two banks. Each
  bank has two data inputs and four key inputs at
  `flash_phy_scramble.sv:97-98`. The operation selector at
  `flash_phy_core.sv:330,372` adds a control path to each bank. The two
  enumeration values in `flash_phy_pkg.sv:100-101` differ. The golden
  checks exercise both data arms, one key input and one operation
  selector, and reject two cross-bank data paths.

### Additional lane checks

The audit checks 808 bit pairs against three RTL relationships independently
of the 20 labels. Each expected pair must occur exactly once in an
`approximate` row. The checker expands matched ordinal ranges and rejects
coarse aliases, extra pairs, unequal widths and duplicate coverage.

- **800 repeated bits.** In `keymgr.sv:148-160,299,361,412` the disabled
  stage can feed `gen_data_i[j]` from `state_o[j % 32]`. The 800-bit width
  comes from `keymgr_pkg.sv:10,15,75` and `keymgr_reg_pkg.sv:10`.
- **Two inverted bits.** UART0's first alert sender can feed both
  `d_i[0]` and `d_i[1]` from the complement of `q_o[0]` in
  `prim_alert_sender.sv:252-253,273-277` (`uart.sv:83-87`).
- **Six inverted enables.** Three I2C cores drive the pinmux enable bus
  at positions 32 through 37 in SDA, SCL order. See `i2c.sv:101-103,130-131`,
  `top_earlgrey.sv:1925,3002-3007` and `top_earlgrey_pkg.sv:577-582`.

The checks cover wiring positions. They do not prove mode reachability
or assess the remainder of the report individually. The new report keeps
all 99,201 previous source, destination and kind combinations, including
their prior lane mappings. The 6,372 additional combinations are approximate.

## Open output spot checks

The cited source is the port map. The warning location itself points to the
child's output declaration.

| Port | Source evidence |
| --- | --- |
| `fifo_d.spare_req_o` | [TL-UL socket line 197](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_socket_1n.sv#L197) leaves the spare request output open while the TL data ports are connected. |
| `u_owner_sw_cfg_digest_1.qe` | [OTP register line 1302](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/otp_ctrl/rtl/otp_ctrl_reg_top.sv#L1302) leaves `qe` open and connects `qs`. |
| `u_prim_secded_72_64_dec.syndrome_o` | [ECC register line 75](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/otp_ctrl/rtl/otp_ctrl_ecc_reg.sv#L75) leaves the syndrome open and consumes `err_o`. |

## Reproduce

Run from the repository root with the existing Release binary, slang
development package and benchmark dependencies. Prepare the pinned checkout
and filelist using the [benchmark instructions](../README.md) first.
Regenerate the filelist after moving the checkout because it contains
absolute paths. Pass the visitor working directory as `--source-root`
when running the checker elsewhere. Only diagnostic file names can gain a
different prefix. Connection rows and the warning hash use port names.

```bash
set -eu
bench=bench/opentitan
out=build/conn-audit
bin=build/svlens
test "$(git -C "$bench/.ot-src" rev-parse HEAD)" = ed044fc9760bdf9fc075d0015ba1db07fa075355
cmake -S "$bench/conn_audit" -B "$out" -DCMAKE_PREFIX_PATH="$HOME/.local" -DCMAKE_BUILD_TYPE=Release
cmake --build "$out"
args=(--single-unit -F "$PWD/$bench/filelists/top_earlgrey.f" --top top_earlgrey)
"$out/open_outputs" "${args[@]}" > "$out/opens.tsv"
status=0
"$bin" conn "${args[@]}" --format json -o "$out" || status=$?
test "$status" -eq 254
python3 "$bench/conn_audit/check.py" "$out/connect_report.json" "$out/opens.tsv" --source-root "$PWD"
python3 "$bench/sample_connections.py" "$out/connect_report.json" \
  --annotations "$bench/golden/top_earlgrey_connection_sample.yaml"
```
