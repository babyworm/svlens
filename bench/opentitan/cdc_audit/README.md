# OpenTitan CDC audit, 2026-12-22

The pinned design is lowRISC OpenTitan ed044fc9760bdf9fc075d0015ba1db07fa075355
(earlgrey_silver_release_v5). The reference checker is svlens with report
schema 1.7 in Release mode. The default run uses no SDC. Use the filelist from the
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

The audit accepts eight count profiles. Profiles with the same declared
counts cannot be distinguished by count alone. Generate both inputs
with the same binary.

| Profile | VIOLATION | CAUTION | Declared VIOLATION | Declared CAUTION |
| --- | ---: | ---: | ---: | ---: |
| masked | 2,729 | 1,616 | 520 | 1,477 |
| folded | 2,735 | 1,616 | 520 | 1,477 |
| selects | 2,736 | 1,616 | 521 | 1,477 |
| lanes | 2,854 | 1,614 | 521 | 1,477 |
| current | 2,860 | 1,614 | 521 | 1,477 |
| before_projection | 3,078 | 1,614 | 524 | 1,477 |
| before_filter | 3,108 | 1,615 | 540 | 1,477 |
| original | 3,132 | 2,187 | 540 | 2,049 |

The latest profile is `masked` with 877 distinct violation sources. The
historical name `current` is retained for older reports.

In `usb_fs_rx.sv` lines 255–281, the end-of-packet (EOP) setting can change
`packet_valid_d` only while `packet_valid_q` is high. That same condition
forces `packet_start` low. Six crossings from `cfg_eop_single_bit_i` now
report INFO with no bit path to the next values of `bitstuff_error_q`,
`crc16_q`, `crc5_q`, `full_pid_q`, `rx_data_buffer_q` and `token_payload_q`.
This check covers a single register step in stable Boolean logic. It leaves
glitch behavior and dependencies through `packet_end` open.

The [retired rank 47](retired_masked.tsv) was the FP at `token_payload_q`.
The next ranked pair is REVIEW. A timer interrupt can redirect a flash
fetch and influence bank 1 buffer 0 allocation. Whether it can also block
a simultaneous program and prevent a buffer wipe needs mode review.
The other 99 labels are unchanged. The [masked sample](sample.tsv) has
8 FP, 74 REVIEW, 1 TP and 17 UNKNOWN. The FP share among reported paths
is 8% (95% Wilson interval 4.1–15.0%). Measuring a false-positive rate
requires known negatives.

In `folded`, walking shared logic once per group of capture bits resolves one previously
unproven path in both runs. The generated `prim_flash.sv` ties `tdo_o` to
zero (line 116). In `flash_phy.sv` (lines 242 and 279), ANDing this output
with the synchronized debug enable keeps TDO at zero. No bit of
`u_flash_eflash.u_lc_nvm_debug_en_sync` reaches
`u_pinmux_aon.mio_out_retreg_q` through that path in this configuration.
The report records INFO with no bit path. The 100 ranked pairs from
`selects` remain unchanged.

`entropy_src.sv` line 95 selects the block or its stub with the constant `Stub`.
The checker now follows only the chosen side of such a `? :`. This removed 94
violations from the two OTP override inputs to 47 registers of the block. In a
gate netlist from Yosys, neither input reaches any of the 47 without another
register on the way. The [three retired sample rows](retired_selects.tsv) were
UNKNOWN. The new pairs at ranks 98–100 are one FP and two REVIEW.

The profile also lacks 24 unsampled violations from the sizes of the 12 USB IN
endpoints to `oe_shift_reg_q` and `se0_shift_reg_q` in `usb_fs_tx.sv`. The size
only decides between two branches (lines 183 and 191) that assign the same values
to them. The [payload hold check](../../../docs/schema/cdc_report.md#payload-hold)
finds that no bit arrives, now that it can follow the clock gates of the chip. A
gate netlist from Yosys does not have the paths either.

It has two more cautions. `u_aon_timer_aon.u_intr_hw` keeps two interrupts in one
register, `intr_o`, and two synchronizers take one bit each (`Ac_cdc04`). The register
is written in a generate block, where the checker used to count it as one bit wide.

[Separating the alert bits](../../../docs/benchmarks/spyglass-structural-v6-2026-12-22.md)
removed six unsampled OTP paths to the recovery channel. The original
100 ranked pairs are unchanged.

The TL-UL integrity helpers in `tlul_pkg.sv` lines 145–166 read the whole
bus for a reduction into an unused local. Only selected fields reach the
return value.
Tracking those fields excludes `a_ready` from the response payload and
`d_ready` from the command payload. Relative to `before_projection`, 218
violations disappeared before declarations and three after. No violations
were added. The [six retired sample rows](retired_projection.tsv) retain
their earlier UNKNOWN labels for replay. That sample
retained 94 pairs from `before_projection`. Five of the six new pairs at
ranks 95–100 merit review. For the timer to flash counter route, concurrent
host arbitration and immediate program completion remain unproven.

The earlier filter change excludes a direct bypass when a literal high
input selects the register in `prim_filter` at line 48. This removed 27
violations at the USB wake state FF while preserving all 27 corresponding
captures in the filter. Three further violations and one caution came
from the USB link filter. The [retired sample](retired.tsv) covers one
blocked path. The replacement was the Ibex fetch-enable flag,
which feeds CPU sleep and can influence reset cause on low-power entry.

## Fresh review for fd6d044

Run the following on a baseline and a declared report of svlens fd6d044, which
have the `lanes` population. The current checker no longer reports P032, so the
script rejects its reports. Use a fresh directory with `--blank` for a
worksheet without the decisions.

```sh
python3 -B "$audit/resample.py" "$out/base/cdc_report.json" "$out/declared/cdc_report.json" "$out/new"
```

[The review ledger](review-2854.tsv) contains 139 unique pairs. Two AI
reviewers inspected the RTL separately, without access to each other's
judgments, declarations or earlier labels. Both used the same model.
The assessments are provisional pending independent design-owner review.

| Draw | FP | REVIEW | TP | UNKNOWN | Initial agreement |
|---|---:|---:|---:|---:|---:|
| P, 100 paths from 69 sources | 26 | 69 | 3 | 2 | 97/100 |
| S, 40 sources with one path each | 6 | 34 | 0 | 0 | 40/40 |

The share labelled FP was 26% for paths and 15% for the source-balanced
draw. Approximate 95% Wilson intervals are 18.4–35.4% and 7.1–29.1%.
They describe sampling variation only. These estimates use all findings
sampled before declarations, including unresolved cases. No negative-case
population or measured review time is available. REVIEW indicates a
plausible dependency, with no claim of a functional failure.

* P covers distinct (source, destination) pairs uniformly. Rank by SHA-256
  of the UTF-8 strings seed, `path`, source and destination separated by NUL.
  Use seed `svlens-20261222-fd6d044`. S ranks the 878 unique sources with
  seed, `source`, source, then selects the lowest-ranked destination with
  seed, `within`, source and destination. P034 and S39 are the same pair.
  S estimates the average within-source share. It cannot establish how many
  sources have any false alarm. Keep the denominators separate.
* P's 26 FP judgments came from 12 sources. Four involve functional clock
  relationships (P019, P030, P033, P041). The other 22 concern path
  feasibility, including mutually exclusive selections, constant controls
  and intervening registers. P062, for example, requires the same CSR
  address to select MIP and PMPCFG1. P030 uses complementary edges of
  one SCK. Half-cycle timing, mode changes and scan remain outside the
  judgment. A structural dependency may still warrant a glitch check.
* P069, P078 and P079 share one depth-two FIFO defect, reproduced below.
  The judgments count reported paths, not independent failures.
* Reviewers disagreed on P023, P063 and P089. The recorded P063 path
  explicitly names `trst_ni`. The strap gates this reset, so it needs
  reset-release review even though TDO data is registered. P023 needs a
  full integrity-path check. P089 has combinational command data and a
  registered request. Whether both can affect output enable together
  remains open. These last two stay UNKNOWN.
* Example declarations leave 23 of the P rows (3 FP, 17 REVIEW, 3 TP)
  and 11 of S (4 FP, 7 REVIEW). These subsets were not sampled separately
  from the residual 521. The declarations document assumptions.
* P028 and P060 overlap the older path sample and retain REVIEW. S40
  changes from UNKNOWN to REVIEW because the PWM inversion bit reaches
  MIO sleep mode 3. The old sample is frozen below for reproducibility.
  Different draws and reviews of the same software cannot measure a trend.

The script checks both full sets of violation pairs, domains, rules and
relationships before replay. An unchanged set cannot detect an RTL edit
that preserves endpoints. Use the pinned design and checker.

## Historical sample

In the `selects` profile with 2,736 unsuppressed VIOLATION rows from 878
sources, **9 of 100 sampled rows** were judged spurious in the functional RTL. The 95% Wilson interval
for the fraction labelled FP is 4.8–16.2%. The denominator is reported
crossings. A conventional false-positive rate would need a population of
known negative cases. The effect of human judgement is outside this interval.

* FP (9) means an infeasible dependency, wrong bit, register boundary or
  related functional clock pair. Half-cycle timing and scan modes remain open.
* TP (1) is a confirmed structural dependency with a reproduced transfer
  failure. The original review overlooked the depth-two generate branch.
* REVIEW (73) means a plausible data or control crossing that merits a check.
  This includes documented stability assumptions. A review is not a defect.
* UNKNOWN (17) means an unresolved route, bit mapping or operating mode.
  Assigning all unknowns to FP would give 26 of these 100. This is a sensitivity
  check on the sample only.

The unit is a row, so high fanout sources have proportionately more weight.
Rank distinct (source, destination) pairs by SHA-256 of UTF-8 seed
`svlens-20261221`, NUL, source, NUL, destination. Take the lowest 100
without replacement. `audit.reviewed_sample("selects")` reconstructs the
historical sample and RTL evidence from [sample.tsv](sample.tsv) and
[retired_masked.tsv](retired_masked.tsv). The endpoint pair identifies
each finding across runs. IDs belong to the report in which each pair was
first sampled. This is an AI-assisted RTL
review without independent owner adjudication. The earlier 91.9% estimate
used stratification on 10,045 rows and different criteria. Do not infer an
improvement in precision from the difference.

## SPI output enable and USB wake

The earlier review followed the CSB data pin at index 15. The same
registered chip select gates SD0 output enable in `spi_host_fsm.sv`
lines 469–494. SD0 enable goes to index 0 in `top_earlgrey.sv` line 3088.
The default USB pullup index is also 0. Thus the filter can observe a
change even though the CSB pin is elsewhere. Removing only the CSB guard
in a temporary copy removes this sampled path. It requires review for the
actual target configuration. This reclassification and the FIFO finding
change the original 11 FP labels to 9 without changing the sample.

## Depth-two FIFO counterexample

The sampled `cfg_ec_rst_timer` depends on the FIFO read enable. In the
pinned [FIFO decoder](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/prim/rtl/prim_fifo_async.sv#L262-L268),
the low bit of the decoded write pointer uses the read pointer synchronized
to the **write** clock. That signal reaches `empty_rclk`, then `rvalid_o`,
then the AON timer enable. Looking only at the registered data path missed it.

After one accepted write the synchronized write pointer is 01 and the
return pointer is 00. The decoder produces 00, so the FIFO still looks
empty. With ready held high, Verilator 5.032 observed zero reads in
12 read cycles. Changing the XOR operand to the synchronized write pointer
in a temporary copy delivered the word once. The unmodified depth-four
control also delivered it once. This is a digital functional counterexample
for this revision. Metastability and behavior in silicon remain unmeasured.

The [paired test](test_fifo_pointer.py) checks that only 33 Ac_cdc01
violations disappear, three per affected FIFO across 11 instances. The
expected changes are two read pointers and one timer per instance.
In `masked`, the original and modified runs give 2,729 and 2,696 violations,
or 520 and 487 with declarations. These deltas measure an RTL change. The
benchmark checkout and normal analyzer results are unchanged.

```sh
python3 -B bench/opentitan/cdc_audit/test_fifo_pointer.py build/svlens --simulate
python3 -B bench/opentitan/cdc_audit/test_fifo_pointer.py build/svlens --declared
```

Verilator is needed only for `--simulate`. Both commands use the prepared
filelist and temporary output directories.

## Declarations and residuals

The [supplied example](top-earlgrey-declarations.yaml) contains ten experimental
assumptions including broad interrupt and register patterns. Its owner labels
carry no sign-off authority. Before adopting a declaration, verify every sink
and exception, including OTP updates, software writes, interrupt pulse widths,
DFT and reset. In `masked`, 2,209 violations and 139 cautions become INFO. The 83 matched
sample violations include 66 REVIEW, 12 UNKNOWN and 5 FP rows. An assumption can
therefore hide a useful review.

All **520** residual violations are asynchronous Ac_cdc01 with no recognized
synchronizer, from 227 sources. USB supplies 93, SPI device 82, system reset
83, pinmux 42, lifecycle 42 and SPI host 0 another 28. The largest destination
is pinmux (122). Of 520, 495 have combinational hints, 247 mention conditional
wide capture and 168 involve independent destinations. Hints overlap.
`residual.tsv` gives every pair, domain, IP and secondary hint.
`summary.json` gives the full counts. `candidates.yaml.txt` groups existing
quasi-static suggestions by source. Every line is commented and reasons are
empty. Never turn these into declarations without reviewing the capture windows.

## CAUTION policy

Baseline 1,616 consists of 929 divided, 619 asynchronous, 66 port-boundary
and 2 unclassified. The example leaves 1,477, changing only asynchronous
(480). The 66 ports belong to CAUTION. Review their external timing contracts.

* Send `timing.tsv` to static timing analysis (STA). Of 929 rows, 391 go
  from IO div4 peripheral to IO peripheral and 391 to IO div2 peripheral.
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
  That separate comparison recorded 3,132 violations and 2,183 cautions.
  Explicit conflicting relationships and unsupported phase options
  prevent this extension.
* The FIFO pointer and divided sets overlap on 8 rows. `joins.tsv` lists
  81 prior pointer cautions plus 12 added joins. To reproduce the control,
  rebuild 9ec3834 with only src/cdc/reconvergence.cpp from e5c6856. The
  control had 2,175 cautions. Set subtraction on endpoints adds exactly
  [these 12](added.tsv) and removes none. Eleven are pointers, so the
  current pointer total is 92 (63 write and 29 read). All 93 joins remain
  open. Twelve require bit mapping before any conclusion.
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

## Divided-clock review

Before applying TSV offsets or writing review files, the audit compares
the divided CAUTIONs in both reports by signal endpoints, rule, directed
domains, edges and full native phase declaration. Row order and finding
IDs can change. From schema 1.6 on, each report must supply both sampling edges
and exactly one `divided_clock_pairs` entry per group. Its `cautions` count
and `phase_id` (null when absent) must agree with the individual crossings.
Schemas 1.4 and 1.5 can omit edges and the group table.

`clock-phases.yaml.txt` groups the 929 divided CAUTION rows from the
first JSON input by directed domain pair and both clock edges, largest
groups first. The pinned design has 15 groups. Both clocks use rising
edges in 927 rows. Two rows have opposite edges, one in each direction.
Four of the 929 rows describe request/acknowledge port boundaries.
These identify clock domains without establishing an internal FF path.
Older reports leave missing edges blank.
`summary.json` records `clock_groups` and `disabled_clock_templates`.

Every line in the template is commented. For one operating mode at a time,
verify both edges and the waveform in STA. Fill in the signed integer
`offset_ps` (reference capture edge minus reference launch edge), reason,
owner and date. Copy only reviewed `kind: divided-clock` entries into
the same `declarations` list as other `--declare` entries. Use unique IDs.
Regenerate the first report with the phase declarations alone and the
second with the same phases plus the supplied signal declarations.
One reference offset cannot describe every edge of divided clocks.

`timing.tsv` retains both edges and the native `clock_phase` ID, offset,
reason, owner and date. A group already declared in the first report gets
a comment in place of a duplicate proposal. Inconsistent declarations
within a group or a phase ID shared across groups fail the audit.
`setup_reference` and `hold_reference` preserve separate MCP references
including `unspecified`. Missing references stay blank. `timing_review`
lists the native checks. Conflicting or unpaired exceptions take priority
in the review instructions. Phase annotations leave severity unchanged.

For older inputs, `audit.py --phases FILE` accepts a tab-separated header
`source_domain`, `dest_domain`, `offset_ps`, `reason`. Use exact directed
names from `timing.tsv` and identify the mode, edges, waveform and source
in the reason. Unknown, duplicate, already declared or multi-edge pairs,
empty reasons and malformed offsets fail. This TSV affects the audit only.
