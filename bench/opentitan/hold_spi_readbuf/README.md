# Earlgrey SPI read-buffer index after reset

The sender `u_spi_device.u_readcmd.readbuf_idx` feeds the read-buffer
address used by `u_spi_device.u_memory_2p.u_mem.b_rdata_o`. This check
allows arbitrary memory requests and software writes. It concerns the
sender alone.

From the repository root with the pinned Earlgrey file list and Yosys
with Slang on PATH, run

```sh
python3 -m unittest bench.opentitan.hold_spi_readbuf.test_readbuf
python3 bench/opentitan/hold_spi_readbuf/readbuf.py --output /tmp/spi-readbuf
```

The optional `--net` accepts a trusted flattened Slang JSON from the same
checkout. The runner checks the clock, asynchronous load and reset for
each bank in `expected.csv`. It verifies that the actual D cone contains
exactly 15 register bits, comprising the index, four main state bits and
the low ten address bits. The full 32-bit address is retained for replay.

## Sender condition

Keep `scanmode_i=4'b0101` (Off) and `dio_in_i[12]=1` (CSB deselected)
during and after assertion of `u_spi_device.rst_ni`. In the extracted
top, `rst_spi_n` stays low while CSB is high. System reset loads all three
banks with zero. After release, only the index leaves reset. SAT checks
that on every input clock edge, the 15 zero bits imply no flip and a zero
next index. Other address bits and the command inputs stay arbitrary.

## Selected transaction

`selected.vcd` starts from the same reset, then lowers CSB and presents
a three-byte READ (opcode 0x03, address 0x0003ff) at the decoded command
and serial-to-parallel interfaces. At step 27, MainOutput and address
bits 9 through 0 all high assert readbuf_flip. At step 28, the index is
one. Raising CSB resets the address and state while preserving that one.
A later idle interval therefore cannot establish a zero index on its own.

The replay supplies decoded bytes and counts at the read-command inputs.
It does not prove pin-level command reachability, SRAM data capture or
receiver timing.
