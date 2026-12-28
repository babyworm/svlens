# Shared CSR read lanes

Can both synchronized values affect one captured bit at a fixed read address?
[The fixture](csr_pair.sv) reduces four read selections to one bit each.
The controls combine both values with XOR at the first address. Each source
also passes through its own two-flop synchronizer. A shared destination
and the final error mux appear in every case.

| PAIR | First address | Other addresses | Original receiving lanes |
| --- | --- | --- | --- |
| 0 | ADC channel 0, 0x64 | One-shot interrupt, 0x78 | 8 |
| 1 | ADC channel 0, 0x64 | ADC channel 1, 0x68 | 7:2 |
| 2 | Pinmux wake cause, 0x96c | Sleep status, 0x56c, 0x570, 0x7a8 | 7:0 |
| 3 | USB link resume or AV empty, 0x000 | USB frame, 0x010 | 7:6 |

[Labels](csr_pair.csv) apply only to the final read FF. Score both
`dut.tx_a -> dut.meta_a` and `dut.tx_b -> dut.meta_b` for Ac_cdc03 at
`dut.rdata[0]`. Require both structural paths in every run. With MERGE=0
the two data inputs occupy different case branches. With MERGE=1 the
first address depends on both. Other addresses, source protocols, latency
before the read mux, software combining separate reads and analog behavior
are outside this reduction. Three alternative pinmux sleep inputs share
one representative variable because each address selects a single field.
In the USB example the status bit is link resume on lane 6 and AV empty
on lane 7. Each lane is compared to the corresponding USB frame bit.

Run these commands from this directory. Repeat the CDC run for each
PAIR and MERGE in the CSV.

```sh
python3 -B check_csr.py
svlens cdc --top dut -G PAIR=0 -G MERGE=0 --format json -o /tmp/csr-0-0 csr_pair.sv
python3 -B check_csr_source.py /path/to/opentitan
```

The [Yosys oracle](csr_oracle.sv) evaluates all four assignments to the
two data pins at a common address, keeping acknowledge, error, write and
previous FF value identical. It proves the influence of each input at
every binary valuation, then asks SAT whether both can influence one
capture. No CDC report supplies a label. The optional source check reads
the original generated register files, checks each address table for
duplicates and verifies 38 relevant field locations.

## Overlapping address controls

[The masked decoder](mask_pair.sv) checks whether both raw address
predicates can match before the priority of the case statement takes
effect. Run `python3 -B check_masks.py` to emit CSV labels or
`python3 -B check_masks.py /path/to/svlens` to check all 676 ordered
pairs. Each label comes from evaluating both predicates on all eight
possible addresses, stopping at the first common match.

The 386 disjoint pairs must keep both two-stage crossings at INFO.
The 290 overlapping pairs must keep the reconvergence caution.
Overlapping predicates can violate the promise of a unique case even
when RTL simulation chooses just one arm. These labels describe the
decode overlap, separate from the joint influence measured by the
Yosys oracle.

## RTL provenance

Adapted from lowRISC OpenTitan, Apache-2.0, revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`.

* Under `hw/ip/adc_ctrl/rtl`, `adc_ctrl_core.sv:529-535,548-577,622-633`
  and `adc_ctrl_intr.sv:116,126` connect the two channel FIFOs and
  one-shot status. `adc_ctrl_reg_pkg.sv:313-318` and
  `adc_ctrl_reg_top.sv:3136-3141,3603-3615,3651-3661` select the fields.
* Under `hw/ip/pinmux/rtl`, `pinmux_wkup.sv:181-187` synchronizes the
  cause bit. `pinmux.sv:275-285,356-358,392-394,428-430` connects the
  sleep and wake fields. Under `hw/top_earlgrey/ip/pinmux/rtl/autogen`,
  `pinmux_reg_pkg.sv:501-502,644,757` and
  `pinmux_reg_top.sv:24912-24955,25529-25537,26020-26029` select them.
* Under `hw/ip/usbdev/rtl`, `usbdev.sv:579-587,611-618,634-641,835-859`
  routes frame status and the two interrupt events. The generated
  `usbdev_reg_pkg.sv:548-552` and
  `usbdev_reg_top.sv:1955-1967,6062-6066,6761-6769,6826-6827` put them
  at distinct addresses on the same lanes.
* `hw/ip/tlul/rtl/tlul_adapter_reg.sv:89-97` captures the read result.
  The reduced circuit observes normal operation after reset.
