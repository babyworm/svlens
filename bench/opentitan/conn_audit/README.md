# OpenTitan connectivity warning audit, 2026-12-21

All **8,464** warnings in the default `top_earlgrey` run matched explicit
open output ports in the elaborated RTL. There were **0 contradictions**
and **0 unresolved** for the structural claim that the output is unconnected.
The run used svlens `9ec3834` (Release) and
[OpenTitan `ed044fc9`](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355)
(`earlgrey_silver_release_v5`).

## What was measured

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
- The separate [connection sample](../golden/top_earlgrey_connection_sample.yaml)
  confirmed 20/20 labeled rows among 158,313 connections, five in each
  direct/approximate and ranged/unranged stratum. The run also recorded
  25,247 bit-flow gaps. This sample does not validate unexamined rows or gaps.

An explicit open can be deliberate or a design mistake. Defect-level
false positives and missed defects remain unknown without independent
design-intent labels. No other warning class occurred in this run.

## Spot-check examples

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
The checker reads paths relative to the directory where the visitor ran.

```bash
set -eu
bench=bench/opentitan
out=build/dac-20261221/conn-test
bin=build/dac-20261221/main/svlens
test "$(git -C "$bench/.ot-src" rev-parse HEAD)" = ed044fc9760bdf9fc075d0015ba1db07fa075355
cmake -S "$bench/conn_audit" -B "$out" -DCMAKE_PREFIX_PATH="$HOME/.local" -DCMAKE_BUILD_TYPE=Release
cmake --build "$out"
args=(--single-unit -F "$PWD/$bench/filelists/top_earlgrey.f" --top top_earlgrey)
"$out/open_outputs" "${args[@]}" > "$out/opens.tsv"
status=0
"$bin" conn "${args[@]}" --format json -o "$out" || status=$?
test "$status" -eq 254
python3 "$bench/conn_audit/check.py" "$out/connect_report.json" "$out/opens.tsv"
python3 "$bench/sample_connections.py" "$out/connect_report.json" \
  --annotations "$bench/golden/top_earlgrey_connection_sample.yaml"
```
