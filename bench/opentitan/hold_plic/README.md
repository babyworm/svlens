# Earlgrey PLIC interrupt sampling

This benchmark checks which FFs feed each interrupt lane and whether the
gateway samples its input on every rising edge out of reset. It makes no
claim about source stability, clock availability, synchronization, or
silicon safety. An unconditional sample can still have an unproven hold
check.

Use the [OpenTitan setup](../README.md) to run `fetch.sh` and
`gen_filelist.py` for `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
From the repository root, with Yosys and its slang plugin on PATH
(tested with Yosys 0.72+34), run

```sh
python3 -B bench/opentitan/hold_plic/test_plic.py
python3 -B bench/opentitan/hold_plic/plic.py --output build/plic \
  --report bench/opentitan/results/top_earlgrey/cdc/cdc_report.json
```

Omit `--report` to generate only the independent reference. The script
checks the [reviewed inputs](sources.sha256), including the generated
generic flop, and uses two separate Yosys front ends.

* Slang flattens the SoC. The extractor follows the actual packed
  `intr_vector` concatenation through the PLIC ports to the D pins of
  `u_gateway.src_q`. It checks bit order, clock and active-low reset.
  `endpoints.csv` lists the driving FF bits before any report is opened.
  ID 0 is tied low. Of IDs 1–179, 167 are wires. IDs 65–70 (SPI device)
  and 154–159 (flash) each AND a state and enable bit upstream. These
  masked FFs cannot be treated as individual wire copies. GPIO lanes
  0–31 map to IDs 33–64. The 191 bit paths reduce to 160 register pairs.
  Of those, 25 share the exact receiver clock net after port aliases.
  Distinct nets can share a clock root.
* The Verilog front end reads the original 180-lane gateway with added
  observers. [SAT](gateway.ys) proves that every `src_q` bit equals the
  input sampled at a rising edge with reset inactive, from arbitrary
  prior state. For negative controls, reset the gateway, pulse IDs 1–179
  for one edge in level mode, then sample zeros with no claim or
  completion. Both `ip_o` and `ia` retain all live bits on the second edge.
  This is a receiver test with free inputs, without a whole-chip
  reachability assumption. Both results appear in `gateway.log`.

The optional `observations.csv` groups exact register pairs. Read the
match counts first. A missing or duplicate row leaves the direct flag
blank. On a single match the flag records presence of a true
`direct_capture` marker independently of `hold_status`. A blank hold
status means no status was supplied. The neighboring `ip_o` and `ia`
columns check for erroneous direct markers on the retaining controls.
No same-clock omission counts as a CDC miss.
