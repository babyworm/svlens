# SRAM MAIN acknowledgement timing probe

A receiver can see a stable bit and still consume the wrong response.
This original timing reduction uses the first possible write enables
from the [Earlgrey KDI control cone](../hold_kdi_response/README.md).
It exercises a **single synthetic bit**, one grant and one rewrite.
The labels are for this model only. They do not settle a chip-level CDC
finding or predict that the real response data changes.

## Cut and labels

In [probe.sv](probe.sv), the first OTP edge after release is edge 0.
It grants a pending SRAM MAIN request and registers the acknowledgement.
Two MAIN flops synchronize the toggle. The third MAIN edge after the grant
captures the bit. Both sides start at matching parity. The model assumes
a pending request until consumption, no escalation, no clock stalls, no
reset after release and no sampling delay from metastability. It starts at
a grant boundary. The common reset initializes this cut only.

The offered bit starts at zero and changes once to one on the selected
OTP edge. The key and seed-valid cases use edges 6 and 11, respectively.
These are the earliest **enable** edges in a separate control experiment.
The probe fixes that timing and a changing value. Later writes, unchanged
data and further transactions require different tests.

[expected.csv](expected.csv) counts all noncoincident phase orders at
each integer frequency ratio. The ratios are stress cases, not Earlgrey
clock specifications. `late_phases` counts changes between the preceding
MAIN edge and capture. `mismatch_phases` compares the post-capture sample
with the pre-grant bit in [delivery.yaml](delivery.yaml).

| Scenario | OTP edges per MAIN period | Late phases | Mismatched phases |
|---|---:|---:|---:|
| key clear / late / early | 2 / 3 / 6 | 0 / 3 / 0 | 0 / 3 / 6 |
| seed clear / late / early | 3 / 4 / 11 | 0 / 1 / 0 | 0 / 1 / 11 |

For ratio `r`, the first MAIN edge follows `k` OTP edges including the
grant, with `1 <= k <= r`. Additional MAIN edges before the first grant
leave the reset state unchanged. The next two MAIN edges follow
`k+r` and `k+2r` OTP edges. A rewrite on zero-based edge `w` is late if
`k+r <= w < k+2r`. Any `w < k+2r` produces a mismatch. In both early
cases the rewrite precedes the last data-hold window in every phase.
Even a successful periodic data-hold check cannot establish delivery.

## Replay

With Icarus Verilog on PATH, run from the repository root.

```sh
b=bench/opentitan/hold_probe
python3 -B "$b/check.py"
python3 -B "$b/check.py" --svlens build-release/svlens
```

[replay.sv](replay.sv) checks grant, rewrite and capture timing, including
a further MAIN edge to reject repeated consumption. It counts both events
directly on all 29 phase orders. The optional comparison reads the frozen
labels before running svlens. The free-clock data-hold check must find a
violation in every case. Each periodic check must report a violation if
any phase fails its own property. A delivery failure must be a mismatch.
The periodic diagnostic does not replace the primary verdict.

To verify the two sender bounds with Yosys, reuse the trusted `dut.json`
produced by the [response extractor](../hold_kdi_response/README.md).

```sh
python3 -B "$b/check.py" --cone build/kdi-response/dut.json
```

The SAT prefix proofs require only a grant of `01000` at OTP edge 0.
Two additional witnesses select Flash after SRAM MAIN and require an
enable exactly one edge after the corresponding quiet prefix. This checks
the control cut separately from the synthetic replay. The script does
not authenticate an externally supplied cone.

## RTL references

The paths refer to lowRISC OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355` (Apache-2.0).

* `hw/top_earlgrey/rtl/autogen/top_earlgrey.sv:2365-2380` connects SRAM
  MAIN to response slot 0. `hw/ip/otp_ctrl/rtl/otp_ctrl_kdi.sv:142-145`
  maps this slot to grant 3.
* `hw/ip/sram_ctrl/rtl/sram_ctrl.sv:177-181,207-252` holds the request,
  selects the return-data path and samples it on ACK.
* `hw/ip/prim/rtl/prim_sync_reqack_data.sv:20-26,58-81` leaves the return
  data unregistered. `hw/ip/prim/rtl/prim_sync_reqack.sv:67-175` registers
  ACK and synchronizes it across two receiver stages.
