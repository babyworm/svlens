# Earlgrey holds after reset

Use [this SGDC](top-earlgrey-postreset.sgdc) to reproduce a collection of
local operating conditions on `top_earlgrey` at OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. Each result is conditional.
The experiment does not establish the reachability of one complete chip
boot or the behavior of firmware. Keep the declarations-only report and
the [CSR idle experiment](top-earlgrey-csr-idle.md) for comparison.

## How to read a result

* `source_invariant` allows arbitrary state at the beginning of a fixed
  interval. HW_CFG uses IdleSt during observation. Its reset value is
  ResetSt. A later operating state cannot seed a reset proof.
* `reset_invariant` requires an actual asynchronous load. Where multiple
  resets are listed they must overlap before the first release. Hold the
  local premises from release, including the absence of software writes.
  An interrupt programmed before entry can still fire in a CSR idle window.
* `receiver_invariant` keeps every destination bit at its starting or
  reset value, even with arbitrary sender activity. Inspect the reason
  for a continuing reset, a proof from release or arbitrary-state feedback. The clock or write enable may still toggle.
* `mode_masked` requires independent mode levels to block every data
  path from this sender. Another sender can still reach the destination.
* `reset_masked` allows the payload to change. Separately proven register
  values block all modeled paths into the receiver. `reset_held` requires
  a constant asynchronous load and continuing assertion, as on a
  deselected SPI interface. The original structural warnings stay visible.
* `no_path` is an exclusion in the modeled bit graph. It can depend on
  mode levels. `direct` describes sampling. Neither establishes a safe
  release, metastability tolerance or a general transfer protocol.

The main gate is enabled, scan is Off, low power is inactive and the
listed flash resets are inactive. The 25 write constraints apply to
individual register banks. They leave hardware event inputs free. Strap
resampling is inactive during observation. The lifecycle bit used for
the debug sender is shared by reset and ProdEnd. Ordinary Prod has a
different bit value. USB J applies at the IP inputs (CIO), ahead of both
sampling stages and pin reversal. Forcing J after that mux would conceal
two [pin reversal paths](../hold_usb_guard/README.md). The sampled inputs
start at zero. No USB packet-end or interrupt-enable value is supplied.

## Replay

Use the [pinned checkout and filelist](../README.md). From the repository
root run the following with Bash. Keep both runs on the same binary and
check the reports for setup warnings. Exit 254 includes outstanding findings.

```bash
set -eu
b=bench/opentitan
a=$b/cdc_audit
out=build/earlgrey-postreset
mkdir -p "$out"
for tag in default postreset; do
    opts=()
    if [ "$tag" = postreset ]; then
        opts+=(--sgdc "$a/top-earlgrey-postreset.sgdc")
    fi
    rc=0
    build-release/svlens cdc --single-unit --top top_earlgrey \
        -F "$b/filelists/top_earlgrey.f" --format json -q -o "$out/$tag" \
        --declare "$a/top-earlgrey-declarations.yaml" "${opts[@]}" || rc=$?
    test "$rc" -eq 254
done
python3 -B "$b/hold_diff.py" "$out/default/cdc_report.json" \
    "$out/postreset/cdc_report.json" --require-same-pairs --csv "$out/pairs.csv"
python3 -B "$b/hold_postreset.py" "$out/pairs.csv" --csv "$out/regression.csv" \
    --usb-report "$out/postreset/cdc_report.json"
```

## Search effort and cold TAP experiment

Run a separate report with `--hold-extra-steps 2147483647` for one more
pass on budget-limited rows. This does not change the circuit model.
The original profile leaves TRST propagation to the checker.

The [TAP induction](../hold_straps/README.md) supplies two further facts
when scan stays Off and sampling is disabled from pinmux reset. The
declared system reset is an alias of the pinmux reset under these
conditions. To replay the composed proof, run the independent strap
checks below first. Then append the two proven consequences in a separate
file. Do not use these assumptions during boot sampling or when retaining
a previously selected TAP.

```bash
cp "$a/top-earlgrey-postreset.sgdc" "$out/cold.sgdc"
cat >> "$out/cold.sgdc" <<'SGDC'
set_case_analysis -name u_dm_top.trst_n_muxed -value 0
set_case_analysis -name u_lc_ctrl.trst_n_muxed -value 0
SGDC
rc=0
build-release/svlens cdc --single-unit --top top_earlgrey \
    -F "$b/filelists/top_earlgrey.f" --format json -q -o "$out/cold" \
    --declare "$a/top-earlgrey-declarations.yaml" --sgdc "$out/cold.sgdc" \
    --hold-extra-steps 2147483647 || rc=$?
test "$rc" -eq 254
python3 -B "$b/hold_diff.py" "$out/default/cdc_report.json" \
    "$out/cold/cdc_report.json" --require-same-pairs --csv "$out/cold.csv"
python3 -B "$b/hold_postreset.py" "$out/cold.csv" --csv "$out/cold-check.csv" \
    --usb-report "$out/cold/cdc_report.json"
```

With checker revision `6e6eaae` each run retained 172,220 structural
rows and 2,799 pairs with data hold or direct capture classifications.
The declarations-only run had 2,343 unproven pairs. The post-reset
profile had 114 at default effort and 84 with the extra pass. With
the independently established TAP resets these counts were 88 and
58. All 26 affected receivers retained their structural warnings. The
checker treats the supplied reset levels as assumptions. It does not
read or verify the separate SAT certificate. A proof of hold may
coexist with a warning on an unsettled control, as for the KMAC idle
signal in the deeper run.

For a same-profile comparison, revision `dea2a90` had 2,130 unproven
pairs with the post-reset profile and 2,114 with the extra TRST levels.
Both numbers use that revision's default search. Check each pair before
using a count as evidence. Earlier scalar folding hid some register
aliases. The newer checker retains such paths as conditional proofs
or unresolved checks.

## Separate interval after clock hints settle

Use this additional experiment only after verifying the
[clock hint proof](../hold_clock_hints/README.md). Apply both clock manager
resets, release both and keep them inactive. Keep CSR writes off and
wait for **two completed rising edges** of `clk_main_i`. Do not include a
sample coincident with the second edge. This condition guarantees that
the four hints are high. It does not guarantee that a status FF has
already captured the new value.

```bash
cp "$out/cold.sgdc" "$out/settled.sgdc"
cat >> "$out/settled.sgdc" <<'SGDC'
set_case_analysis -name u_clkmgr_aon.clk_main_aes_hint -value 1
set_case_analysis -name u_clkmgr_aon.clk_main_hmac_hint -value 1
set_case_analysis -name u_clkmgr_aon.clk_main_kmac_hint -value 1
set_case_analysis -name u_clkmgr_aon.clk_main_otbn_hint -value 1
SGDC
rc=0
build-release/svlens cdc --single-unit --top top_earlgrey \
    -F "$b/filelists/top_earlgrey.f" --format json -q -o "$out/settled" \
    --declare "$a/top-earlgrey-declarations.yaml" --sgdc "$out/settled.sgdc" \
    --hold-extra-steps 2147483647 || rc=$?
test "$rc" -eq 254
python3 -B "$b/hold_diff.py" "$out/cold/cdc_report.json" \
    "$out/settled/cdc_report.json" --require-same-pairs --csv "$out/settled.csv"
python3 -B "$b/hold_postreset.py" "$out/settled.csv" --csv "$out/settled-check.csv" \
    --usb-report "$out/settled/cdc_report.json"
```

This later window leaves 46 pairs unproven. Of the 13 mode masks, 12
replace unresolved checks and one replaces a KMAC hold with an unsettled
control. All 13 retain the prior structural categories. The four paths
whose sender is itself a hint register remain unproven violations. Keep
the earlier 58-pair result for the interval that includes startup.

## Independent checks

The regression script checks 526 endpoint pairs, including direct
captures and negative controls. The [IRQ](../hold_irq_reset/README.md),
[USB register](../hold_usb_receiver/README.md) and
[system reset FIFO](../hold_sysrst_fifo/README.md) extractors enumerate
their targets without reading a svlens report. The
[SPI sample](../hold_spi_reset/README.md) was selected from a report.
It checks which resets actually assert when CSB is high. A different
proof may still resolve a pair whose reset stays inactive. These numbers
measure agreement on defined checks. They cannot estimate full-chip recall.

Run the independent Yosys and Slang replays with

```bash
for group in irq_reset spi_reset sysrst_fifo straps lc_prod usb_idle usb_receiver \
             clock_hints pinmux_retention; do
    python3 -B -m unittest discover -s "bench/opentitan/hold_$group" || exit 1
done
```

The USB miter includes 72 sensitive and 36 independent pairs with
arbitrary initial state. In the post-reset report all 72 sensitive pairs
are reported and the other 36 are absent. Of the 72, the checker proves
receiver retention on 60 and sender retention on 12. This comparison
measures the presence of a structural dependency in a selected sample.

The [clock hint](../hold_clock_hints/README.md) proof distinguishes
two settling edges from a later CSR sample. The base SGDC leaves the four
synchronizer outputs free. A wire alias of a sender cannot be used
to justify its own hold. The [pinmux proof](../hold_pinmux_retention/README.md)
also covers a warm wake-up followed by a fresh sleep request.

The [strap](../hold_straps/README.md), [lifecycle](../hold_lc_prod/README.md)
and [USB](../hold_usb_idle/README.md) cases explain further conditions and
counterexamples. The FIFO replay demonstrates why an active transaction
must still be checked even if both pointers provably stay at zero before
configuration.
