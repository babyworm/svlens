# Earlgrey interrupt sources before software configuration

After each peripheral's active-low asynchronous reset, its interrupt
enable and registered interrupt outputs remain zero while writes to its
register bank stay disabled. Hardware events and interrupt state remain
free. The result ends when software can write the bank. An idle interval
starting after configuration has no such guarantee.

[Expected labels](expected.csv) cover 114 source registers in 18 IPs.
The 145 bits drive PLIC IDs 1–64 and 71–151. The IDs for a row start at
`first_id` and span `width` consecutive lanes. Each row corresponds to
two conditional receivers, `top_earlgrey.u_rv_plic.u_gateway.ia` and
`top_earlgrey.u_rv_plic.u_gateway.ip_o`. The 228 pairs share 114 sender
proofs. PLIC input sampling at `src_q` is a separate direct copy.
The selected IDs exclude the SPI device's combinational interrupts and
the AON timer synchronizers. The proof covers neither clock timing nor
CDC safety when software enables an interrupt.

## Reproduce

Use OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`, the
[pinned Earlgrey filelist](../README.md) and Yosys with Slang on PATH.
Run from the repository root.

```bash
python3 -B bench/opentitan/hold_irq_reset/irq_reset.py --output build/irq-reset
python3 -B -m unittest discover -s bench/opentitan/hold_irq_reset
```

The [extractor](irq_reset.py) enumerates PLIC routes from the flattened
design without reading svlens output. It checks the clock, reset, FF
polarity and lane mapping, including the `intr_timer_en` alias at ID 125.
The [miter](miter.sv) uses the actual asynchronous load and D inputs.

1. Reset clears every enable and output regardless of the prior state.
2. For each lane, an enable of zero and a low `reg_we` at its bank imply
   that the next enable and output are both zero. Other banks can write.
   This proves retention by induction over any number of source edges.

The output includes `irq_reset.csv`, the extracted circuit, a replayable
`prove.ys`, its log and two WaveJSON controls. In `configured.json` all
145 outputs can rise from a previously enabled state with writes disabled.
In `write.json` every enable can rise from zero when writes are allowed.
These are witnesses at independent local register interfaces. They make
no claim about simultaneous bus transactions or full-chip reachability.
