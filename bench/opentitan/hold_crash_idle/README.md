# CPU dump and wake recording in Earlgrey

Run from the repository root after preparing the pinned Earlgrey file list.
Yosys with the Slang plugin must be on PATH.

```sh
python3 -m unittest bench.opentitan.hold_crash_idle.test_crash_idle
python3 bench/opentitan/hold_crash_idle/crash_idle.py --output /tmp/hold-crash
```

The runner elaborates the RTL independently of svlens. It checks each FF's
asynchronous load, reset and clock, then exports the exact D cones with named
inputs. The optional `--net` accepts a trusted flattened Slang JSON from this
same checkout. `expected.csv` lists seven banks including the four 32-bit
slots. `prove.ys` checks three one-step induction obligations with reset
inactive. The reset values in the CSV establish their bases.

## CPU dump

The four Ibex sources are MEPC, the I-cache output address, the ID-stage PC
and the last load/store address. The entire 128-bit dump stays free in SAT.

```text
reset -name u_rstmgr_aon.local_rst_n -value 0 -async
set_case_analysis -name u_rstmgr_aon.u_reg.reg_we -value 0
```

After this local reset and with no software writes from release, CPU_INFO_CTRL.EN
stays zero even on hardware requests. Every slot retains its prior value on
clock edges. The slots have a **different** reset, `u_rstmgr_aon.rst_ni`.
It must stay inactive for arbitrary prior data to survive. Starting the slots
at zero additionally requires that reset to have acted. The two local controls
show a write of 1 to offset 0x18 with the bank unlocked, followed by an event
capturing all 128 ones.

## Wake recording

The two Ibex paths from fetch enable and the synchronized enable enter via
the CPU sleep input to the power manager. After `u_pwrmgr_aon.rst_ni` with
`u_pwrmgr_aon.u_reg.reg_we=0` from release, CONTROL.LOW_POWER_HINT remains
zero. SAT also checks the decoded `u_pwrmgr_aon.low_power_hint` and the
low-power entry input are zero. Consequently the fall-through input is true
exactly in FastPwrStateFallThrough, independent of CPU sleep. Other wake
sources remain free.

A separate stronger contract requires no new rising edge of low power after
reset, i.e. `u_pwrmgr_aon.i_wake_info.start_capture=0` on every edge. Under
this condition record_en and all seven info bits stay zero even with arbitrary
W1C traffic. Both low_power_q and its delayed sample reset to 1. Observing
low power at 0 later cannot by itself establish the history.

The four wake controls cover a write to offset 0x10, re-entry arming recording,
and two FallThrough edges with a previously enabled hint and recording. Holding
the other relevant inputs fixed, changing CPU sleep changes bit 5 of info.
These are local edge witnesses. Their complete system histories, asynchronous
timing and reachability through the bus or FSM are outside this check.
