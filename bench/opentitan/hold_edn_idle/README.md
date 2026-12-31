# EDN0 acknowledge at the Earlgrey KDI

The [test](edn_idle.py) proves that `u_otp_ctrl.u_otp_ctrl_kdi.edn_ack_i`
stays low after two active-low asynchronous resets have asserted together,
`rstmgr_aon_resets.rst_sys_n[1]` and `u_otp_ctrl.rst_ni`. Keep
`u_edn0.u_reg.reg_we=0` from the first release. Both resets load
constants, so staggered release can only hold an initialized bit or
allow its proved update.

Together with the [KDI lane test](../hold_kdi_idle/README.md), this
explains the three `nonce_out_q` pairs in the [window](../cdc_audit/top-earlgrey-window.csv).
An arbitrary ACK can permit a write in that test. This experiment
supplies the missing low ACK condition from EDN0 and OTP reset history.
It does not constrain the separate valid input for the other four pairs.

Starting at that single pin, the extractor follows drivers through the
flattened RTL and recursively adds each discovered FF's D cone. It checks
clock and reset pins and takes the initial values directly from the
asynchronous load inputs. The 14 bits are

* EDN clock, 9 bits. Enable, endpoint 1 ACK state (six bits), destination
  phase and registered ACK.
* OTP clock, 5 bits. Both ACK synchronizer stages, source phase and
  two packer depth bits.

Requests, priority mask, synchronized request, endpoint availability,
packer clear, address hit, register error and enable write data are free
controls. The [miter](miter.sv) checks that the reset state is satisfiable,
then proves ACK low and every D equal to its reset value in that state.
This gives induction for arbitrary clock ordering, since any subset of
the 14 bits can update or hold. The proof uses no svlens verdicts or
payload data. It excludes analog effects and makes no whole-chip claim.

Two [controls](expected.csv) check the assumptions. With only EDN reset,
unconstrained OTP state can produce an ACK. Allowing a register write
from reset can set the enable D input. Neither witness establishes a
reachable chip-level violation or a later ACK after the write.

## Replay

Prepare the [Earlgrey filelist](../README.md) for revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355` and put Yosys with Slang on PATH.
From the repository root run

```sh
b=bench/opentitan/hold_edn_idle
out=build/edn-idle
python3 -B "$b/edn_idle.py" --output "$out"
diff -u "$b/expected.csv" "$out/results.csv"
(cd "$out" && yosys -Q -s prove.ys)
python3 -B "$b/test_edn_idle.py" -v
```

Use `--net PATH` only with a trusted flattened JSON from the same
checkout. The runner checks [source hashes](sources.sha256) locally.
The two WaveJSON controls contain only three Boolean signals.
