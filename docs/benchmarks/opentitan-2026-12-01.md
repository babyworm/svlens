# Structural backlog validation — 2026-12-01

Pinned OpenTitan remains `ed044fc9760bdf9fc075d0015ba1db07fa075355`.
The baseline is branch `codex/analysis-depth-2026-10-08` at `8f6ef41`.
Fault-injection catalogs remain outside this repository in
`~/work/svlens-fi-archive`; counts measure mutant-versus-control detection,
not general completeness or whole-design precision.

## P0: captures inside sequential case statements

The original unsynchronized case-item reproduction exited zero and omitted
`data_a -> dout` entirely, while its `if` equivalent reported `Ac_cdc01`.
Seven initial regression sections failed with absent data crossings. Both
the FF classifier and the shared assignment collector skipped case bodies.

Both now collect normal, wildcard, and pattern-case bodies and default arms.
One-bit literal case matches retain selector polarity; a default takes the
complement of modeled item matches. Unmodeled choices overapproximate loads
without inventing a synchronized qualifier, preserving outer capture gates.
A shared constant-case selection helper prevents inactive branches from
entering either FF metadata or connectivity edges.

The expanded regression passes 26 assertions: unsynchronized item/default,
outer synchronized gate, synchronized selector/default, both selector levels,
wildcard/pattern captures, and an inactive constant branch. CDC golden passes;
CTest is **868/868**; public catalog is **246/246**; SpyGlass catalog is
**197/197**, including new `Ac_unsync02_case_capture`. That mutant adds an
actual `cdc:VIOLATION:Ac_cdc01` relative to its synchronized case control.

### Every SoC CDC row change

Normalized row comparison removes only report IDs, which can be renumbered.
There are four added rows, no removed rows, and no changed existing rows:

| Source | Destination | Rows | Verdict and RTL evidence |
|--------|-------------|-----:|--------------------------|
| `u_spi_device.u_reg.u_cfg_tx_order.q` | `u_spi_device.u_p2s.out_shift` | 3 | `VIOLATION Ac_cdc01`: the SingleIO, DualIO, and QuadIO assignments at `spi_p2s.sv:125,129,133` each use `order_i`. `spi_device.sv:197,692-708` connects the peripheral-clock register to the SPI output-clock shifter without a synchronizer. |
| `u_spi_device.u_reg.u_cfg_rx_order.q` | `u_spi_device.u_s2p.data_q` | 1 | `CAUTION Ac_cdc02`: `spi_s2p.sv:44-69` uses `order_i` in the case-selected bit-order mux before capture. `spi_device.sv:198,676-690` connects the peripheral-clock register to SPI input-clock logic without a synchronizer. |

TX emits the same endpoint pair three times because three assignments use it;
the existing equivalent if/else traversal also preserves such duplicates.
Those rows are not three independent physical crossings. Software assumptions
about stable configuration are not RTL synchronization or SDC constraints.
The SPI clock roots are unlabeled in this analysis, so these rows are
documented by the source audit rather than added to the benchmark's
named-root reference frame. The C++ and fault-injection checks lock the
case-capture behavior without weakening that existing root-label gate.

The SoC changes from **364** to **368** report rows: **8 violations / 344
cautions / 16 infos**. Conn remains **97,726** rows, byte-for-byte equivalent
as a row multiset. The benchmark gate passes without changing the conn sample
manifest or any existing expected classification.

This repairs a structural false negative; it does not prove the bundled-data
protocol, metastability safety, or arbitrary pattern-case semantics.
