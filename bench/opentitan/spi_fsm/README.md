# SPI host FF paths and one-step influence

[labels.csv](labels.csv) covers all 650 ordered pairs of distinct registers
in OpenTitan `spi_host_fsm` with `NumCS=1`. Each row compares a source
register's Q with a destination register's D. The 26 registers include
`csaat_q`, which can disappear during dead logic removal.

* `structural=1` means at least one pin path exists through combinational
  cells between the two registers. Each cell output sees all its inputs.
  Yosys with Slang finds 253 such pairs after process lowering and cleanup.
* `functional=1` means changing only the source Q vector can change at
  least one destination D bit. Yosys SAT finds 227 such pairs. Another 26
  have a structural path with no functional effect. The other 397 have
  neither.

The two copies share every input and all other Q values. Active-low reset
is released. Software reset, stall inputs, commands and current FF values
are free binary values. The checker rejects undefined comparison outputs
and tests every pair, including those with no reported edge. These are
single-clock, combinational results. They do not establish reachability
from reset, legal SPI transactions, timing safety or CDC violation rates.

## Replay

Use Python 3.10+, Yosys with the Slang plugin and OpenTitan commit
`ed044fc9760bdf9fc075d0015ba1db07fa075355`. The checker verifies
[the four source digests](sources.sha256) before elaboration. It omits
the three input protocol assertions. The first command verifies both
columns independently of svlens.

```sh
check=bench/opentitan/spi_fsm/check_spi.py
python3 -B "$check" --checkout bench/opentitan/.ot-src
python3 -B "$check" --svlens build-release/svlens --strict structural
python3 -B "$check" --report path/to/cdc_report.html \
  --instance top_earlgrey.u_spi_host0.u_spi_core.u_fsm
```

Both scoring modes compare the observed directed FF edges with each
label column. They write extra and missing pairs as JSON on stdout and
verification messages on stderr. Select `--strict structural`
or `--strict functional` to require an exact match on that column.
An edge can be correct structurally and extra under the functional test.

## Example

In `hw/ip/spi_host/rtl/spi_host_fsm.sv` lines 193–198, 294–300 and
315, `lead_cntr_q` can affect the next state only in `WaitLead`.
Staying in `WaitLead` clears `state_changing`. Entering
`InternalClkHigh` clears `byte_starting_cpha0`. Both cases give zero
at `byte_starting_cpha1`'s D input. The same counter can change
`spi_host_st_q` and `sck_q` at the next clock, providing positive controls.
