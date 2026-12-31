# Earlgrey hold checks in a quiescent window

The [window profile](top-earlgrey-window.sgdc) exercises local digital
conditions at OpenTitan revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
The default budget yields zero `unproven` results among 2,799 directed
pairs. This count includes 148 direct captures and 892 path
exclusions. Neither result proves a transfer protocol. The structural
report still contains 442 violations and 1,477 cautions.

The [46 cases](top-earlgrey-window.csv) were selected from a previous
unresolved report. The reference circuits use independently extracted RTL.
The CSV names the proof directory and the expected svlens classification,
structural category and lane where applicable. This targeted set cannot
measure whole-chip recall or defect prevalence.

## Conditions and limits

The profiles combine block-level obligations. The RTL tests establish
local implications, including negative examples. They leave simultaneous
reachability of the combined conditions in a complete boot open. SGDC
case levels alone do not establish initialization, an elapsed number of
clock edges, absence of earlier traffic, or continuing clock activity.

* Follow the [post-reset history](top-earlgrey-postreset.md). The
  asynchronous resets used by a joint proof must overlap before either
  releases. Keep scan Off and CSB inactive during reset too. Inhibit
  strap sampling and resampling since pinmux reset. The lifecycle bit
  excludes ordinary Prod. The [strap test](../hold_straps/README.md)
  explains the two cold TAP reset consequences.
* The [inferred profile](top-earlgrey-inferred.sgdc) adds consequences
  of the local histories, including closed RAM B ports, no USB frame
  start or link reset, and a low power hint of zero. The main gate is
  observed enabled. No case level fixes the four clock-hint outputs.
  This profile leaves 15 open pairs with the extended search.
* The released profile starts from inferred. It replaces two fixed Flash
  reset levels with one asynchronous DM reset declaration, giving 57 case
  levels and 16 reset declarations. The [DM extractor](../hold_dm_idle/dm_idle.py)
  follows the three aliases through buffers in the pinned RTL. The writer
  must be in reset before the first release and stay in reset. Under that
  history the DMCONTROL word retains its reset value, including the
  ndmreset bit read by the synchronizer. Its Ac_cdc04 caution remains.
  This closes one of the 15 open pairs. Thirteen previously resolved
  pairs also change their proof to a reset invariant. Neither the alias
  check nor the SGDC file establishes that history on a running chip.
* The window profile has 19 reset declarations and 47 case levels.
  It inhibits writes at 27 CSR banks including both LC interfaces. In
  the reset manager only the CPU_INFO_CTRL.EN write strobe is held low.
  The [DMI FIFO proof](../hold_dm_idle/README.md) requires the writer
  to be in reset before the first release and throughout observation.
  The reader and DM registers start at reset. This derives an idle
  request without fixing DMI valid. Keep VBUS sense low from USB reset
  release. The debug and Flash reset pins share a net. The window uses
  its reset declaration in place of the earlier inactive case levels.
  Assert the resets used by each proof together. This includes LC and
  Flash for the RMA acknowledgement. No case level fixes the synchronized
  RMA request. One separately proven lane excludes the transition out of
  StWait towards RMA. The [independent RTL proof](../hold_lc_token_idle/README.md)
  checks the command inputs, two LC state bits and both pipeline stages.
* The window also derives six internal signals. The
  [CPU dump and wake checks](../hold_crash_idle/README.md) derive
  `CPU_INFO_CTRL.EN` and `low_power_hint` from reset and their
  respective write restrictions. The [USB ingress proof](../hold_usb_idle/README.md)
  derives the absence of SOF and link reset from the device pins.
  Hold D+ high, D− low and D high from the first release. D+ takes
  two USB edges to propagate. The SE0 filter requires six consecutive
  samples, so it stays clear even during those two edges.
  Both [RAM B port requests](../hold_dual_port/README.md) stay low
  under the peripheral reset histories. In SPI Device the system
  reset must also initialize the RX and TX controllers. In USB the
  proof includes the input synchronizer startup.
* The [EDN0 control proof](../hold_edn_idle/README.md) derives a low
  KDI `edn_ack_i` from overlapping EDN0 and OTP resets with EDN0 CSR
  writes disabled from the first release. The 14 control bits and 256
  sender bits establish three nonce holds. The separate KDI valid
  response still requires a case level.
* Keep `state_raw_q[4]=0` in each of [partition 2](../hold_otp_idle/README.md)
  and [partition 5](../hold_boot_done/README.md) at every observed source
  edge with reset inactive. The two masks are independent. One sample
  cannot ensure the output gates remain stable. Keep KDI
  `scrmbl_valid_i` low during observation.
* The ROM comparator can change before completion. The two destination
  stages delay use until the comparator is stable. Both asynchronous
  resets must first assert together. No ROM state bits are fixed.
  The [71 RTL transitions](../hold_boot_done/rom_edges.csv) include
  unused states and allow independent old or new samples of every bit.
  Boot, software programming, packet traffic, response edges, a prior
  RMA transaction, partial resets, and phase changes need separate checks.
  Recheck asynchronous fanout and physical timing separately.

## Independent reference circuits

The eleven directories contain the extraction code, assumptions, and
instructions to replay proofs and counterexamples with Yosys and Slang.

| Cases | Reference | What is checked |
| ---: | --- | --- |
| 12 | [SPI FIFOs](../hold_spi_fifo/README.md) | Firmware controllers and FIFO pointers from reset |
| 1 | [SPI read buffer](../hold_spi_readbuf/README.md) | Address, command state and read index |
| 4 | [Two-port RAMs](../hold_dual_port/README.md) | B writes and B reads separately, A remains live |
| 5 | [USB link](../hold_usb_link/README.md) | Frame, address, two event lanes and link state |
| 4 | [Clock hints](../hold_clock_hints/README.md) | Two completed edges before observing the second stage |
| 6 | [Crash and wake capture](../hold_crash_idle/README.md) | Four dump paths and two wake paths masked from reset |
| 4 | [OTP KDI](../hold_kdi_idle/README.md) | Key and seed status between valid responses |
| 3 | [EDN0 and KDI](../hold_edn_idle/README.md) | No ACK from reset and no nonce update |
| 3 | [OTP and ROM](../hold_boot_done/README.md) | Partition 5 retention and synchronized ROM completion |
| 3 | [Lifecycle and Flash](../hold_lc_token_idle/README.md) | Two token paths and a five-state ACK proof |
| 1 | [Debug control](../hold_dm_idle/README.md) | DMCONTROL and the reset request bit |

The [receiver inventory](../hold_kdi_idle/README.md#independent-receiver-inventory)
starts at the same three KDI senders without a list of target receivers.
It covers the seven main-clock pairs and three more on a gated clock.
The [grant-to-write bounds](../hold_kdi_response/README.md) address
active traffic separately. They leave external response timing free.

For the USB event paths only bit 3 is invariant. Bit 4 can change.
The two-port RAM result excludes the specified transfer direction.
It does not establish that the memory contents are stable.

## Replay

Prepare the [filelist](../README.md), then run the following from the
repository root. Use a fresh output directory. The pinned design has
structural findings, so the expected CDC exit status is 254. A warning
that SGDC assumptions were ignored invalidates the experiment.

```bash
set -eu
b=bench/opentitan
a=$b/cdc_audit
out=build/earlgrey-window
mkdir -p "$out"
cp "$a/top-earlgrey-postreset.sgdc" "$out/settled.sgdc"
cat >> "$out/settled.sgdc" <<'SGDC'

# Derived from pinmux reset with sampling disabled and scan Off.
set_case_analysis -name u_dm_top.trst_n_muxed -value 0
set_case_analysis -name u_lc_ctrl.trst_n_muxed -value 0

# Further test: wait for both main edges before sampling status.
set_case_analysis -name u_clkmgr_aon.clk_main_aes_hint -value 1
set_case_analysis -name u_clkmgr_aon.clk_main_hmac_hint -value 1
set_case_analysis -name u_clkmgr_aon.clk_main_kmac_hint -value 1
set_case_analysis -name u_clkmgr_aon.clk_main_otbn_hint -value 1
SGDC
python3 -B "$b/hold_release.py" --emit > "$out/released.sgdc"
for tag in baseline settled inferred released normal low window high; do
    opts=()
    case "$tag" in
        settled) opts=(--sgdc "$out/settled.sgdc" --hold-extra-steps 2147483647) ;;
        inferred) opts=(--sgdc "$a/top-earlgrey-inferred.sgdc" --hold-extra-steps 2147483647) ;;
        released) opts=(--sgdc "$out/released.sgdc" --hold-extra-steps 2147483647) ;;
        normal) opts=(--sgdc "$a/top-earlgrey-window.sgdc") ;;
        low) opts=(--sgdc "$a/top-earlgrey-window.sgdc" --hold-extra-steps 67108864) ;;
        high) opts=(--sgdc "$a/top-earlgrey-window.sgdc" --hold-extra-steps 2147483647) ;;
        window) opts=(--sgdc "$a/top-earlgrey-window.sgdc" --hold-extra-steps 100663296) ;;
    esac
    mkdir -p "$out/$tag"
    rc=0
    build-release/svlens cdc --single-unit --top top_earlgrey \
        -F "$b/filelists/top_earlgrey.f" --declare "$a/top-earlgrey-declarations.yaml" \
        --format json -q -o "$out/$tag" "${opts[@]}" > "$out/$tag/run.log" 2>&1 || rc=$?
    test "$rc" -eq 254
    if grep -q 'assumptions ignored' "$out/$tag/run.log"; then exit 1; fi
done
python3 -B "$b/hold_release.py" --check "$out/inferred/cdc_report.json" "$out/released/cdc_report.json"
for tag in low window high; do
    python3 -B "$b/hold_window.py" "$out/baseline/cdc_report.json" "$out/$tag/cdc_report.json" \
        --default-window "$out/normal/cdc_report.json"
done
python3 -B "$b/hold_lanes.py" "$out/settled/cdc_report.json" --csv "$out/lanes.csv"
for tag in settled inferred released window; do
    python3 -B "$b/hold_diff.py" "$out/baseline/cdc_report.json" \
        "$out/$tag/cdc_report.json" --require-same-pairs --csv "$out/$tag/changes.csv"
    python3 -B "$b/hold_postreset.py" "$out/$tag/changes.csv" \
        --usb-report "$out/$tag/cdc_report.json" --csv "$out/$tag/checks.csv"
done
for group in spi_fifo spi_readbuf dual_port usb_link clock_hints crash_idle \
             kdi_idle edn_idle kdi_response boot_done otp_idle lc_token_idle dm_idle; do
    python3 -B -m unittest discover -s "$b/hold_$group"
done
```

The baseline has 2,343 unresolved pairs. The settled comparison adds the
two TAP reset levels and four clock hints to the post-reset profile.
Observe after the two shared clock edges required by the hint pipelines.
With this same file and 2,147,483,647 extra steps, revision `6141f39`
leaves 28 open, `16c0e78` leaves 23 and `b27a304` leaves 19.
The nine newly classified pairs cover the USB frame, two USB event
lanes, two wake inputs and four RAM directions. Their rules and
severities stay unchanged. Revision `13f7d64` leaves 16 open in both
the settled and inferred profiles. The three additional decisions concern
the KDI nonce word sent to Flash and SRAM. Each remains a structural
violation.

With the earlier 75 case levels and 19 reset declarations, revision
`fdf4228` leaves 16 open at the default budget and four with
100,663,296 extra steps. At `13f7d64`, all four budget settings
(default, 67,108,864, 100,663,296 and 2,147,483,647 extra steps)
agree with no open pairs. The default retry pool still totals
67,108,864 steps. It can redistribute half to the remaining
step-limited checks. Each search is capped at 16,777,216 steps.
The [power-up cause](../hold_cause/README.md) changes from a structural
violation to INFO with a digital hold proof. The other 15 newly
classified pairs retain their warnings.

At `0dd3c26` the unchanged settled and inferred profiles each leave
15 open at 2,147,483,647 extra steps. Only the ROM transfer gains
a decision. It remains a structural violation. The 47-level window
removes 22 OTP state pins, five ROM pins and the DMI valid pin.
It also narrows the CPU write restriction. In an ablation the power
manager's field-only restriction reopened 15 other checks. Its bank-wide
restriction stays in place. All four budgets agree across the 2,799
pairs with the 47-level profile, including 148 direct captures and 892
path exclusions. The structural warning counts are unchanged.

The checker compares all 172,220 raw endpoint rows with multiplicity.
It requires agreement on the result, rule and severity of each directed
pair across budgets and checks the 46 references in both reports.
The independent post-reset regression checks 526 results and separately
scores 108 free-start USB sensitivity pairs, including 36 negative cases.

## Bit identities on open transfers

The [lane comparison](../hold_lanes.py) uses the settled profile. Six
open checks have 131 independently identified copy paths. The [CPU
dump](../hold_crash_idle/lanes.csv) accounts for 127. Slot 2 bit 0
is a constant and must not be attributed to a sender. Three [link
state bits](../hold_usb_link/status.csv) enter status lanes 11 to 13.
The [DM request](../hold_dm_idle/README.md) contributes the single
`.ndmreset` field. The six checks must be unresolved. Missing rows,
duplicate lanes and extra copies into the reviewed destination bits
fail the comparison, even from a different sender. The CPU slots
include the zero fill. USB frame bits 0 to 10 are outside this sample.
This measures data-arm mapping on these six pairs.
Neither a missing arm nor a correct match establishes payload hold.

## Remove one operating condition

Use the same design, binary, clock declarations and budget for both runs.
To test whether unrelated reset-manager writes can stay enabled, start
with the window and then remove only the CPU dump write restriction.
After the replay above, run the following commands.

```sh
sed '/u_rstmgr_aon.u_reg.cpu_info_ctrl_en_we/d' "$a/top-earlgrey-window.sgdc" > "$out/cpu.sgdc"
mkdir -p "$out/cpu"
rc=0
build-release/svlens cdc --single-unit --top top_earlgrey \
    -F "$b/filelists/top_earlgrey.f" --declare "$a/top-earlgrey-declarations.yaml" \
    --format json -q -o "$out/cpu" --sgdc "$out/cpu.sgdc" --hold-extra-steps 2147483647 \
    > "$out/cpu/run.log" 2>&1 || rc=$?
test "$rc" -eq 254
if grep -q 'assumptions ignored' "$out/cpu/run.log"; then exit 1; fi
python3 -B "$b/hold_diff.py" "$out/high/cdc_report.json" "$out/cpu/cdc_report.json" \
    --without-case top_earlgrey.u_rstmgr_aon.u_reg.cpu_info_ctrl_en_we --csv "$out/remove-cpu.csv"
```

Repeat `--without-case` for each pin removed. The comparison checks
the reported case maps, reset declarations, schema and tool versions,
hold statuses and the complete population. Ordinary diffs can still
compare reports across versions.
The reports cannot establish the exact binary, invocation or design
revision. Removing this write restriction reopens four CPU dump pairs.
