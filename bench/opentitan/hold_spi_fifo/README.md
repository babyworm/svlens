# Earlgrey SPI firmware pointers after reset

Both 13-bit SRAM pointers, `u_fwmode.u_rxf_ctrl.wptr` and
`u_fwmode.u_txf_ctrl.rptr`, stay zero under these conditions on OpenTitan
`ed044fc9760bdf9fc075d0015ba1db07fa075355`.

* The SPI device's active-low `rst_ni` asserts before the interval
  and remains high after release.
* Scan stays Off (`scanmode_i=4'b0101`) and the external chip select
  stays inactive (`dio_in_i[12]=1`) during reset and thereafter.
* `u_spi_device.u_reg.reg_we` stays low from reset release onward.

## Replay

Prepare the [Earlgrey filelist](../README.md) and put Yosys with Slang
on PATH. Run from the repository root.

```sh
b=bench/opentitan/hold_spi_fifo
python3 -B "$b/spi_fifo.py" --output build/spi-fifo
python3 -B "$b/test_spi_fifo.py" -v
(cd build/spi-fifo && yosys -Q -s prove.ys && yosys -Q -s history.ys)
```

The [extractor](spi_fifo.py) checks the [source hashes](sources.sha256)
and elaborates the full top without a svlens report. An optional
`--net PATH` accepts a trusted flattened Slang JSON netlist from that
checkout. Preserve upstream lowRISC attribution and licenses with any
redistributed RTL or netlists.

## What holds

[The inventory](expected.csv) identifies 33 banks and the offsets of
their 158 bits in the [miter](miter.sv). The extractor checks FF polarity
and traces each clock and asynchronous load pin. The retained logic
includes the top-level CSB routing, reset muxes, register write decoder,
firmware controllers and both asynchronous FIFOs' pointer logic.

[Two SAT queries](prove.ys) establish an invariant.

1. With device reset asserted, all 158 asynchronous load pins assert.
   Each bit reaches its own load value independently of prior state.
2. From those values after release, each bit keeps its load value.
   Unrelated registers, CSR address and data, SRAM grants and responses
   stay free. Each bank can therefore advance or stutter independently.

In the second query, `sram_rst_n`, `rst_rxfifo_n` and `rst_txfifo_n`
are high. The [CSB-only check](../hold_spi_reset/README.md) leaves those
domains open. CSB keeps `rst_spi_n` low, so the serial byte counter stays
at seven. No RX data becomes valid, both sides of the RX FIFO stay empty
and the RX controller stays idle. For TX, the firmware write pointer and
its latched copy stay equal to the zero read pointer. The TX controller
stays idle. The checks cover the controllers and FIFO pointer banks.
They leave SRAM contents, receiver timing and physical reset release open.

## Negative controls

`warm.json` starts both controllers in their update states. Both
pointers can advance from zero to four even with CSB high and writes
disabled at that edge. This is a local arbitrary-state witness.
`write.json`, `selected.json` and `scan.json` relax one condition each.
They respectively permit a TX pointer CSR write, an RX counter decrement
and bypass of the local reset.

[Two bounded histories](history.sv) also start from a real reset at
step 1. They require counterexamples to the claim that each pointer
stays zero after an earlier transaction.

| Trace | Applied transaction | Later observation |
| --- | --- | --- |
| `tx.vcd` | Write `0x00040000` at CSR offset `0x28` at step 2, SRAM grant at 5 and response at 6 | Read pointer changes to four at step 12 |
| `rx.vcd` | Select for 32 bits at steps 2–33, then deselect, SRAM grant at 38 | Write pointer changes to four at step 40 with no CSR writes |

The [history queries](history.ys.in) advance each retained bank once per
logical step and keep 80 unrelated state bits at their extracted reset
values. They exercise local CSR and SRAM interfaces with scheduled
responses. No claim is made about physical SPI clock phases, bus
arbitration, simultaneous controller reachability or whole-chip boot.
