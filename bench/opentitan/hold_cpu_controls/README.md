# Earlgrey CPU dump control proof

All four [mapped CPU sources](../hold_crash_idle/lanes.csv) share the
reset manager's dump enable. Under the cold profile below, the enable
cannot assert. The paths remain structural CDC candidates. No transfer
takes place, so data-hold remains untested. Count one control proof and
four affected source groups.

## Reproduce

Prepare [the pinned RTL and file list](../README.md#manual-steps) at
OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Use Python 3.10+
and Yosys with Slang. From the repository root, generate a trusted local
netlist once or reuse an equivalent flattened JSON from this checkout.

```sh
b=bench/opentitan
out=build/cpu-controls
mkdir -p "$out"
export HOLD_CPU_NET="$out/net.json"
yosys -m slang -p "read_slang --top top_earlgrey --single-unit --ignore-assertions -F $b/filelists/top_earlgrey.f
flatten
write_json -noscopeinfo $HOLD_CPU_NET"
python3 -B "$b/hold_cpu_controls/check.py" --net "$HOLD_CPU_NET" --output "$out"
python3 -B -m unittest bench.opentitan.hold_cpu_controls.test_controls
```

The runner checks the source manifests, FF clocks, async loads and reset
values. The caller supplies the netlist provenance. Keep generated files
local. The checker reads no svlens reports and requires no Python packages.

Yosys 0.72+34 produced [31 expected results](expected.csv), 11 UNSAT
proof queries and 20 SAT witnesses. The SAT witnesses intentionally
falsify a property to generate VCDs, so their logs contain `FAIL!`.
Compare `results.csv` to the independent labels. Only a matched run
emits `captures.csv` with `capture=excluded` and
`data_hold=not_exercised` for profile `cold_rv_tap`.
`registers.csv` maps packed Q/D offsets back to RTL signals.

## Cold profile and SGDC scope

Assume a common asserted reset epoch before the participants run.
Individual domains can leave reset at different times and stay released.
The active-low reset pins are `u_pwrmgr_aon.rst_ni`,
`u_pwrmgr_aon.rst_slow_ni`, `u_rv_timer.rst_ni` (also alert handler),
`u_sysrst_ctrl_aon.rst_ni` (also pinmux) and
`u_dm_top.i_dm_csrs.rst_ni`. The extractor checks the aliases. Require
these case values from each corresponding reset release onward.

| Signal | Value |
| --- | --- |
| `u_pwrmgr_aon.u_reg.reg_we` | 0 |
| `u_alert_handler.u_reg_wrap.u_reg.reg_we` | 0 |
| `scanmode_i[3:0]` | 0101 (Off) |
| `u_pinmux_aon.u_pinmux_strap_sampling.dft_sampling_en` | 0 |

SGDC reset declarations and case values during observation alone cannot
establish the shared startup history. The cold boot pulses `strap_en_i`
in power state 5. Forcing it low since reset would block that boot.
Likewise MAIN enable starts low. The proof leaves MAIN, the clock filters,
CPU_INFO_CTRL.EN and the reset manager's local state free. It assumes
ordinary two-valued RTL operation and makes no physical timing claim.

## Why capture stays low

1. [The extracted control pins](extract.py) cover 454 bits. With no power
   or alert writes, 446 bits retain their reset data. The ping state can
   be InitSt or FsmErrorSt. Both inhibit ping requests. The check allows
   arbitrary side inputs and proves the D pins preserve this set. Reset
   and clock stutter also preserve it. Both external reset requests are
   masked, escalation is idle and low-power entry stays zero.
2. The released power FSM advances monotonically within states 0 through
   8. State 5 always goes to 6. The [TAP selector](../hold_straps/) shares
   the controller clock and sees at most one boot sample. DefaultTargetCfg
   maps both strap bits to the same pad. From 00 it can select 00, 01 or
   11. RV TAP selection 10 is unreachable, keeping the writer in reset.
   Recheck this result on boards with independent strap pads.
3. [The DM request FIFO](../hold_dm_idle/) starts with zero pointers.
   A reset writer and initialized reader keep valid low. DMCONTROL bit 1
   therefore stays zero. Taking the writer reset directly as a premise
   would require it held low before reader release and throughout.
4. [The receiver invariant](guards.sv) starts with power state 0 and
   reset cause 3. The two NDM samples may start arbitrarily. They clear
   before cause 0 is possible in state 7 or later. Neither hardware
   reset nor low-power entry is reachable. This rules out both the raw
   dump request and the actual CPU capture enable at every local edge.

## Debug controls

The [window cut](../hold_cpu_window/) writes CPU_INFO_CTRL.EN at step
14 and reaches armed Active at 15. The four VCDs use step 28 as a
common comparison point. This choice puts no bound on latency.

| Waveform | Relaxed condition | Step 28 |
| --- | --- | --- |
| `active_armed.vcd` | None | Armed, no capture |
| `ndm_capture.vcd` | NDM pulse at 26 | Capture with ResetNone |
| `request_capture.vcd` | Request bit 0 high at 15–27 | Capture with HwReq |
| `hint_capture.vcd` | Low-power entry high at 15–27 | Capture with LowPwrEntry |

MAIN opens at step 3. For the last two controls it closes at 19. The
window leaves omitted handshakes free. The witnesses exercise the
receiver boundary and do not establish end-to-end boot reachability.
Separate VCDs isolate a power or alert write, stale fast/slow/alert
storage, DFT resampling, scan bypass, a prior TAP selector, previous
DMI activity and a stale hardware reset cause.
