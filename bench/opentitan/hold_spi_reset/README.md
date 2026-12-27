# Earlgrey SPI deselected reset check

[The 79 candidates](cases.csv) are SPI Device source pairs left open in
one svlens run on the [pinned top_earlgrey design](../README.md),
OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Candidate selection
depends on that report. A separate Yosys SAT check derives reset labels
from the elaborated RTL without reading the report or the expected labels.
This sample cannot measure missed paths.

## Replay

Prepare the checkout and filelist, Python 3.10+ and Yosys with Slang.
Run from the repository root.

```sh
b=bench/opentitan/hold_spi_reset
python3 -B "$b/test_spi_reset.py" -v
python3 -B "$b/spi_reset.py" --output build/spi-reset
(cd build/spi-reset && yosys -Q -s prove.ys)
```

The script verifies the reviewed inputs in `sources.sha256`. By default
it elaborates the filelist afresh. Optional `--net PATH` reuses a trusted
flattened Slang JSON from the same checkout. The caller must verify that
file's provenance. Preserve upstream licenses with shared netlists.

## Property and controls

`top_earlgrey_pkg.sv` assigns CSB to DIO 12. With `dio_in_i[12]=1` and
`scanmode_i=4'b0101` (Off), the SPI device is deselected. The real path
through the pinmux must deliver CSB high. The device's
`u_csb_rst_scan_mux` selects `rst_ni & ~cio_csb_i`, asserting
`rst_spi_n` regardless of the system reset. The proof leaves SPI data,
register settings and write enables unconstrained. Reset inputs at the
SPI device, PLIC and always-on pinmux boundaries are free.

The extractor follows wire aliases and checks the active-low asynchronous
load and constant load value of each affected FF bit. SAT proves that
the selected reset reaches every load pin in 23 banks, 146 bits in total.
`banks.csv` gives the reset root and load values in MSB-first order.
`results.csv` classifies the endpoints in each pair.

| Label | Pairs | Held in reset |
| --- | ---: | --- |
| `both` | 25 | Both endpoints |
| `source` | 17 | Source only |
| `dest` | 5 | Destination only |
| `neither` | 32 | Neither endpoint follows this reset |

* `selected.json` lowers CSB. `scan.json` selects scan mode instead. Each
  change permits all 146 active-low load pins to go high.
* `live.json` keeps both assumptions and shows all other observed
  asynchronous load pins inactive together. The RTL can select FwMode,
  where the SRAM uses the peripheral clock and system reset. The RX and
  TX asynchronous FIFO resets have independent software controls. Neither
  follows CSB. The read-command FIFO pointers do follow CSB, while its
  packed storage uses clocked writes without an asynchronous reset.

`neither` covers 15 interrupt-to-PLIC pairs, 12 firmware FIFO/status pairs
and five memory or read-buffer pairs. It gives no data-change verdict.
Memory references identify the array or indexed port in the original
report. They receive no reset credit. The result checks stable-mode
asynchronous loads only. It does not certify path connectivity, reset
entry or release, FIFO protocol, SRAM collisions, reachable states, or
payload stability during active transfers.
