# Direct capture after asynchronous reset

[reset_copy.sv](reset_copy.sv) has two receiving stages. Each of the six
[behaviors](labels.csv) is tested with both reset polarities and all 16
reset words. A first-stage lane is a copy when it equals one source lane
for every value of the data and enable inputs after reset release.
Reordering the lanes preserves that property. An inversion, even of only
one lane, an unrelated OR input or a conditional load breaks it.

Run from this directory with Icarus Verilog and vvp on PATH.

```sh
python3 check.py
```

The simulator checks asynchronous assertion and the second register, then
records the first stage on the first destination edge after release.
The oracle compares each output truth table with the four input columns.
That gives 64 direct and 128 other cases from 6,144 binary samples. The
finite test measures the stated input relation at this edge. It does not
prove metastability safety or cover arbitrary histories.

From the repository root, run
`python3 tests/test_cdc_payload_hold.py build-release/svlens -k direct_capture_matches`
to check the labels against svlens. For a direct case it also requests a
data-hold diagnostic with 1 and 4 ns periods. The unconstrained input can
change between destination edges. Both the free-clock and periodic models
must exhibit a counterexample while retaining the structural CAUTION.
See [Flash ACK](../../../opentitan/hold_ack/README.md) for the pinned
receiver and stable controls.
