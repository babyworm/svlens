# Earlgrey dual-port SRAM at idle startup

[Four directed pairs](cases.csv) were selected from a prior Earlgrey
hold report. The proof uses the [pinned RTL](../README.md) at
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. It reads neither the
report nor the expected labels. These four examples do not measure
the number of missed paths.

## What the mode establishes

Apply the [listed constraints](mode.sgdc) from reset, with functional
scan mode already active during reset. Assert the named resets before
release and keep them inactive afterwards. Both peripheral CSR banks
have writes disabled from release onward. The script encodes the
constraints directly in Yosys. The SGDC lists their counterparts.

| Device | Physical RAM | B writes to A reads | A writes to B reads |
| --- | --- | --- | --- |
| USB | 512 × 32 | B write disabled | B read register holds |
| SPI Device | 1024 × 36 including parity | B write disabled | B read register holds |

In both devices port A uses the TileLink SRAM window. The checks
require actual `u_reg.reg_we=0` while allowing the SRAM adapter to
accept reads and writes. The two ports share storage. Arbitrary changes
at A can modify memory, even while B never requests access.

* **USB.** At the IP boundary, hold D+ high, D− low and D high.
  The [USB ingress proof](../hold_usb_idle/README.md) runs on the
  same elaboration and establishes `pkt_end_o=0` from reset. It
  checks the CSR reset alias with `u_rv_timer.rst_ni`. SAT then checks
  ten control bits in the IN and OUT state machines and data strobes,
  including `std_write_q` and `pkt_start_rd`. All retain zero.
  Both the regular and partial packet writes and the IN reads are
  disabled by the logic in `usbdev_usbif.sv` lines 182–187 and 257.
* **SPI Device.** With scan Off and `dio_in_i[12]=1`, the actual pinmux
  keeps `rst_spi_n` asserted. The deserializer count stays at seven,
  so it produces no byte-valid pulse. The RX FIFO and SRAM controller
  have separate resets. The proof checks both are asserted during
  system reset, then checks 77 reset-zero bits including mode, software
  TX pointer, RX FIFO pointers and synchronizers, RX and TX controllers.
  In firmware mode the B clock comes from the peripheral clock through
  a gate. The proof allows clock edges independently. CSB high by
  itself cannot flush earlier traffic.

The extractor checks FF clock and asynchronous load pins. SAT proves
the selected state remains at its reset value for every update, so
each clock may also stutter. The proof leaves reads from other storage
free. The reset induction treats packet handling and FIFO state only
within the stated mode.

## Collision controls and limits

At each physical RAM, SAT checks the read-register D equation and the
combined write strobes for defined port controls. It separately proves
`b_req_i=0`, `b_write_i=0`, every B write strobe low and B read data
unchanged under the induction hypothesis. The current memory words are
arbitrary. No assumed value for a mixed-port collision is needed.

`a_0.json` and `a_1.json` show port A read and write requests while B
is idle. `read_b.json` and `write_b.json` allow arbitrary earlier
controller state and require equal addresses and opposite operations.
For SPI the firmware mode and software TX pointer remain zero and the
FIFO and SRAM resets are released. The witnesses show combinational
request combinations. They do not prove protocol reachability or
coincident clock edges in the full chip.

The generic `prim_ram_2p.sv` uses nonblocking assignments. A same-time
read sees pre-write data in this RTL simulation model. The physical
macro's read-during-write result, write/write collisions, clock timing
and transitions into or out of the mode are outside this check.

## Replay

Prepare the pinned checkout and filelist, Python 3.10+ and Yosys with
Slang. Run from the repository root.

```sh
b=bench/opentitan/hold_dual_port
python3 -B "$b/test_dual_port.py" -v
python3 -B "$b/dual_port.py" --output build/dual-port
diff -u "$b/cases.csv" build/dual-port/results.csv
for ip in spi_device usbdev; do (cd build/dual-port/$ip && yosys -Q -s prove.ys); done
```

The script checks `sources.sha256` in this directory and in
`hold_usb_idle`. Optional `--net PATH` accepts a trusted flattened
Slang JSON from that checkout. Verify its provenance separately.
Preserve upstream licenses with shared netlists.
