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

## Deriving inactivity from the TAP reset

The [request inventory](request.csv) follows the asynchronous FIFO
between JTAG and the DM. The extractor checks the ready and valid aliases
at the DM pins and the clocks, reset nets and asynchronous loads on all
four pointer words. Only the valid control cone is needed. FIFO payloads
are outside this proof.

Hold `u_dm_top.trst_n_muxed` low throughout and assert
`u_dm_top.i_dm_csrs.rst_ni` low before releasing it. The first condition
holds the three Gray write pointer bits at their actual reset value of
zero. The second initializes both synchronization stages and the binary
read pointer to zero. [One induction step](request.ys) proves all nine
reader bits stay zero and `dmi_req_valid_i` stays low for arbitrary ready.
It therefore supplies the no-request premise for DMCONTROL above. A
constant high DM reset during observation alone leaves its initial state
unspecified.

* `stale_read.vcd` omits reader initialization. A prior read pointer of
  one makes valid high immediately despite a zero write pointer.
* `stale_write.vcd` omits the writer reset. A prior Gray pointer of one
  gives valid samples 0, 0, 1 across the two synchronization stages.

These controls describe initial states at the FIFO cut. They leave
earlier system operation and physical reset timing open.

## The crossing only samples bit 1

The [one-edge checker](dm.sv) also proves an exact next-state relation
for arbitrary current DMCONTROL and response FIFO bits. At the local
interface let `write` mean an accepted DMCONTROL write. With reset
inactive the next sampled bit is

```
next_ndmreset = dmactive && (write ? request_data[1] : ndmreset)
```

Given an initial zero on bit 1, keep
`dmactive && write && request_data[1]` false on each edge. This allows
reads, unrelated writes and even writes to DMCONTROL. Tests leave every
other DMCONTROL bit free, including the earlier value of dmactive.

The [three witnesses](lane.csv) use complete DMCONTROL words. For
each accepted write SAT proves the full next word and separately
finds a trace where the word changes.

| Trace | Prior word | Write data | Next word | Effect |
| --- | --- | --- | --- | --- |
| `clear.vcd` | 1 | 0 | 0 | Deactivate, keeping ndmreset low. |
| `activate.vcd` | 0 | 3 | 1 | Activate while ignoring the requested ndmreset. |
| `set.vcd` | 1 | 3 | 3 | Raise ndmreset while active. |

These are digital one-edge results at the DMI boundary. They describe
neither a constant word nor a protocol guarantee during active traffic.
