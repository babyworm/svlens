# Earlgrey DMCONTROL and the reset synchronizer

Run from the repository root after preparing the pinned Earlgrey file list.
The commands require Yosys with the Slang plugin.

```sh
python3 -m unittest bench.opentitan.hold_dm_idle.test_dm_idle
python3 bench/opentitan/hold_dm_idle/dm_idle.py --output /tmp/hold-dm
```

The runner checks the pinned files, elaborates the top and walks buffer
aliases from `u_dm_top.i_dm_csrs.dmcontrol_q[1]` (ndmreset) to
`u_rstmgr_aon.u_sync.u_sync_1.d_i`. It verifies both synchronizer D inputs.
It extracts all 32 DMCONTROL bits and the five response FIFO control bits
that determine request readiness. `expected.csv` records the reset data.
The optional `--net` accepts a trusted flattened Slang JSON from the same
checkout.

## Conditional result

```text
reset -name u_dm_top.i_dm_csrs.rst_ni -value 0 -async
set_case_analysis -name u_dm_top.i_dm_csrs.dmi_req_valid_i -value 0
```

With no requests from reset release, DMCONTROL stays zero, including the
bit sampled by the reset synchronizer. A second induction step allows all
DMI traffic except an accepted write to address 0x10. Both steps leave the
FIFO state, response readiness and resume acknowledgement unconstrained.

## Earlier requests matter

The two seven-step VCDs start at the local DMI interface. The harness
loads the RTL reset data, allows the FIFO to leave reset and accepts a
write of 1 (dmactive) at step 3. The second write is accepted at step 5.
The request-valid input stays low for the last two steps.

* `write3.vcd` shows ndmreset staying high after a write of 3.
* `write2.vcd` shows ndmreset changing from 1 to 0 during idle. Writing 2
  also clears dmactive, so the next edge clears ndmreset.

The latter control exercises a bit pattern accepted by the RTL. It makes
no claim about debugger protocol compliance. These local witnesses do not
establish JTAG reachability, lifecycle authorization or receiver timing.
