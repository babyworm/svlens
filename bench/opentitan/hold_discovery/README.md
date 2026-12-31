# Earlgrey SPI command filter

This benchmark fixes the endpoint population from lowRISC OpenTitan
`earlgrey_silver_release_v5` (ed044fc9760bdf9fc075d0015ba1db07fa075355).
It checks the [reviewed files](sources.sha256) before enumerating the paths.
The report is optional. A missing report row cannot remove a pair from the sample.

From the repository root, use the checkout prepared by
`bench/opentitan/fetch.sh`. Both Python tools also accept `--ot PATH`.

```sh
case_dir=bench/opentitan/hold_discovery
out=build/earlgrey-filter
python3 -B "$case_dir/test_discover.py"
python3 -B "$case_dir/discover.py" --output "$out"
python3 -B "$case_dir/formal.py" --labels "$out/labels.csv"
python3 -B "$case_dir/discover.py" --output "$out" \
    --report bench/opentitan/results/top_earlgrey/cdc/cdc_report.json
```

The optional formal step uses Yosys with `clk2fflogic` and the SAT backend.
Pass `--yosys PATH` to select a local installation. Run the two generated SV
files separately as top `filter`, with independent clocks `clk_i` and
`spi_clk_i` and active-low resets `rst_ni` and `spi_rst_ni`.

## Endpoint population

[discover.py](discover.py) reads every command filter subregister instance,
its `reg2hw.cmd_filter` index and its CSR data bit in
`hw/ip/spi_device/rtl/spi_device_reg_top.sv`. The eight words cover every
index from 0 through 255. The parent maps these bits in order into
`cfg_cmd_filter_i` (spi_device.sv lines 362–368 and 854–875). At the
seventh SPI edge, the first seven serial bits choose an adjacent pair.
Index i reaches bit i % 2 for serial prefix i // 2.

Each row of `endpoints.csv` contains one expected path to `cmd_filter`
and one disjoint control to `cmd_info_7th`. Both destinations load on the
same beat. The latter reads the separate command info bank and serial
opcode (spi_device.sv lines 373–387 and spi_passthrough.sv lines 528–551).
The filter bank has no direct FF-to-FF path to that receiver. These labels
concern direct data dependence, excluding effects across intervening FFs.

With a full-chip report, `observations.csv` adds exact endpoint match counts
and reported hold statuses. Zero matches keeps a missing path visible.
An empty control count means its source or destination was absent throughout
the relevant report endpoints. Exclude those controls from scoring. A
structural match alone gives no stability label.

## Hold labels on the reduced circuits

[formal.py](formal.py) instantiates the pinned `prim_subreg` and
`prim_subreg_arb` RTL, extracts the opcode, counter and capture equations
from spi_passthrough.sv lines 395, 436–438, 463–471 and 489–518, and
checks the result alongside each reduction. The cut points are an accepted
CSR bank write and the buffered SPI clock, reset and serial input. The serial
prefix is sent most significant bit first. A symbolic eight-bit index
selects one bit in the chosen word. Yosys checks all 256 choices, with
independent optional preload and late write, in 19 time steps.

* `filter.sv` has the label `changed`. Starting at zero with no preload,
  a one-hot write between SPI edges six and seven changes the selected
  source after the previous receiving edge. The receiver changes from zero
  to that bit on edge seven. Omitting the write keeps both at zero.
* `filter_frozen.sv` has the label `held` **under the configuration
  stability assumption** in spi_device.sv line 362. The reduction inhibits
  writes while SPI reset is released. A preload before release can still
  be captured. A separate one-step proof starts from arbitrary CSR state
  and shows preservation on any system edge without reset or an accepted
  write. Only the system clock and reset can update those registers.

`labels.csv` is emitted after the checks pass. Its 512 rows are paired
conditions on one repeated circuit family. The reductions do not establish
whether firmware allows a late write, whether the bus can issue it at that
time, or whether the full chip satisfies the stability assumption. No
simultaneous edges, mid-transaction reset, or analog behavior are covered.
