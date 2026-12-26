# Earlgrey PLIC conditional captures

Use the [pinned OpenTitan checkout and filelist](../README.md), the
benchmark Python environment and Yosys with Slang. Run at repository root.

```sh
python3 -B bench/opentitan/hold_gateway/test_gateway.py
python3 -B bench/opentitan/hold_gateway/gateway.py --output build/gateway \
    --report bench/opentitan/results/top_earlgrey/cdc/cdc_report.json
```

Omit `--report` to generate the independent reference only. The extractor
verifies the [PLIC inputs](../hold_plic/sources.sha256) and uses the
[existing route extractor](../hold_plic/plic.py) to enumerate interrupt
drivers from the SoC netlist before reading any report. It cuts the
original 180-lane gateway at its ports, including the two receiving FFs,
their incoming logic and the previous sample. Keep the upstream lowRISC
OpenTitan license and attribution with any redistributed netlist.

[Two SAT checks](gateway.ys) must succeed before publishing `endpoints.csv`.
The [monitor](monitor.sv) checks the following properties.

1. For arbitrary state and inputs at an active edge outside reset, each
   next active and pending bit follows its lane's request, prior state,
   claim and completion. Other input lanes cannot affect that bit.
2. From reset the test sender raises one interrupt, drops it for a claim,
   and raises it again either before or after completion. SAT covers
   every live ID and both trigger modes. At the last receiver edge, a
   late change sets both bits. A held high level sets both in level mode
   and sets neither in edge mode. The test checks successful acceptance,
   claim and completion before examining the final sample.

The schedule uses a synthetic sender at the gateway interface. It does
not prove the upstream writer can produce the sequence under the actual
clock gates, reset or firmware. AND paths require the other operand high.
No physical timing or metastability is modelled.

The 382 paths group into 270 pairs on different clock nets and 50 on
identical nets. The latter are outside the CDC denominator. The
`control_dest_bit` lane is disjoint for this one-edge data path. It
belongs to the same receiving register, so do not count it as a
register-level negative. Optional `observations.csv` records exact pair
hits, misses, exclusions and ambiguous rows. Missing endpoints remain
in the denominator even with an empty report.
