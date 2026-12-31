# Earlgrey CSR idle check

This independent Yosys SAT experiment checks storage in SPI Device and
USB Device at one source clock edge. The assumption is local to each
`u_reg` block. Its `reg_we` is low and its active-low `rst_ni` stays high.
An idle software bus alone does not prevent hardware updates.

## Replay

Use [the pinned checkout and filelist](../README.md) for OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`, Python 3.10+ and Yosys
with Slang. From the repository root run

```sh
b=bench/opentitan/hold_csr_idle
python3 -B "$b/test_idle.py" -v
python3 -B "$b/idle.py" --output build/csr-idle
(cd build/csr-idle/spi_device && yosys -Q -s prove.ys)
(cd build/csr-idle/usbdev && yosys -Q -s prove.ys)
(cd build/csr-idle/rxerr && yosys -Q -s prove.ys)
```

The generator checks the reviewed RTL hashes in `sources.sha256`, then
elaborates the whole filelist and extracts the combinational cones. It
requires no svlens report. Keep the upstream lowRISC OpenTitan licenses
and attribution with any redistributed netlist.

## Dataset and proof limits

`csr_idle.csv` contains one row per directly instantiated `prim_subreg.q`
FF bank. Wire-only `prim_subreg_ext` outputs and separate write pulses
are outside this population. `source` identifies the register. `lo` and
`width` locate its bits in the miter and witnesses.

| Peripheral | Held banks / bits | Open banks / bits |
| --- | ---: | ---: |
| SPI Device | 411 / 793 | 8 / 38 |
| USB Device | 111 / 235 | 67 / 75 |

The `idle` column refers to the register block cut. Pre-edge Q, address,
write data, register error and `hw2reg` are independent inputs. The
extractor checks every FF's clock and async-load polarity and wiring.
[The miter](miter.sv) applies the real D or asynchronous load value.
For all held banks SAT proves both write enables are low and every bit
is unchanged. A separate satisfying assignment in each block changes
all open bits at once through its unconstrained hardware interface.

* Dropping the write constraint lets every bit of each SPI command-filter
  word change at its own address, from 0x34 through 0x50 in steps of four.
  USB ISO changes at 0x5c. `write_*.json` records the selected address,
  write enable, write data, old and updated values.
* Dropping the reset constraint allows all held bits to change together
  with `reg_we=0`. `reset.json` records the asserted reset and values.

The `integrated` column retains universal exclusions and checks seven
additional paths with the surrounding peripheral hardware connected.
Pre-edge flops beyond each retained path are still free.

* SPI RXERR stays held. The error event is tied off in `spi_device.sv`
  lines 280 and 294, and its test pulse at lines 346–347 requires a write.
  The proof checks both old Q values. Removing the write constraint
  exposes the interrupt-test write at address 0x08, bit 3, in
  `rxerr/test.json`.
* Five other SPI interrupt flags can set and the USB device address can
  clear without a software write. Each `event.json` records a witness.
  The remaining 68 hardware paths are `unchecked` at this wider boundary.

An open label means the retained logic admits a change. Reachability from
reset and through the upstream bus has not been checked. A held label
extends across an interval only if the assumptions apply on every source
edge and no asynchronous reset occurs between edges. These source labels
give no guarantee of destination capture, physical timing or whole-chip
CDC safety.
