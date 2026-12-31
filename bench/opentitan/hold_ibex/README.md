# Timer interrupt and Ibex CSR writes

At a fixed Ibex clock edge, changing only `irq_timer_i` cannot change the
next state of 16 PMP configuration registers, 16 PMP address registers or
either trigger register through the CSR read-modify-write logic.

This result covers one local data route. The timer can change `irq_pending_o`
through `mip & mie_q` and thereby affect `clock_en` in `ibex_top.sv:177–185`.
Controller feedback, clock gating, timing and subsequent edges are outside
the proof. Keep the full-chip endpoint pairs unlabelled for data hold.

## Reproduce

Use the [pinned OpenTitan checkout](../README.md), Python 3 and Yosys with
the Slang plugin (tested with Yosys 0.72+34). From the repository root run

```sh
python3 bench/opentitan/hold_ibex/prove.py build/earlgrey-ibex
python3 bench/opentitan/hold_ibex/test_ibex.py
```

The script checks [source hashes](sources.sha256) for lowRISC OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355` (Apache-2.0). It elaborates
`ibex_cs_registers` using the configuration in `top_earlgrey.sv:745–783`,
`ibex_top.sv:117–119` and `ibex_core.sv:137–139,914–930`. The output
directory contains the extracted netlists, generated miter, scripts and logs.
After a successful proof and both witness checks, `targets.csv` lists the
34 destinations, write addresses, widths and local verdicts. Endpoint
selection uses the RTL hierarchy and addresses without any svlens report.

## Property and controls

Each of two copies gets the same arbitrary 1,441 current state bits, other
inputs and resolutions of RTL don't-care constants. Reset is deasserted.
One copy receives timer 0 and the other timer 1. SAT checks all 641 target
D bits including hold multiplexers, all 34 write enables and the following
address constraints in `ibex_cs_registers.sv`.

* Only MIP (`0x344`) may show a difference on `csr_wdata_int` through a
  set or clear operation (lines 285–289, 343–348, 730–735).
* Each PMP configuration enable requires `0x3A0 + (i >> 2)`, each address
  enable requires `0x3B0 + i`, and the trigger control and value registers
  require `0x7A1` and `0x7A2` (lines 1046–1047, 1090–1096, 1318–1321).

For every address, a second check starts from the RTL reset values with
access, operation enable and debug mode high. A CSR set of `0x04040404`
must enable and change exactly the selected targets. This exercises all
34 groups at the block interface. SAT also requires witnesses for a change
in write data bit 7 under this command and a change in `irq_pending_o`
from arbitrary state. The regression injects a direct timer bypass to one
PMP D input and requires a counterexample.
