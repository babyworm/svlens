# Reduction inputs at a module boundary

This original fixture models a byte-wide producer and an odd-parity setting. It follows the wiring in OpenTitan release `earlgrey_silver_release_v5`, commit `ed044fc9760bdf9fc075d0015ba1db07fa075355`. [uart_core.sv lines 172–200](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/uart/rtl/uart_core.sv#L172-L200) connects a FIFO byte to the transmitter data port and reduces the same byte with XOR for the parity port. The packed register's `ctrl.parity_odd.q` field contributes one bit. [uart_tx.sv lines 65–68](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/uart/rtl/uart_tx.sv#L65-L68) uses the result when parity is enabled.

[parity.sv](parity.sv) isolates the parity pin, omits the state machines and reduces the configuration register to two bits. The first two receivers have the same expression in direct and named-wire form. Ten controls exercise subsets, masking, the six bitwise reductions, cancellation and a configuration-only result.

Each [label](labels.json) lists all producer bit ordinals that can affect a receiver input. `tx` denotes the byte. `cfg[1]` selects odd parity and `cfg[0]` is reserved. An empty list means no dependence. Computed connections are reported as `approximate` because a contributing bit need not be copied unchanged.

Run `python3 check_oracle.py` with Icarus Verilog and `vvp` on PATH. It samples the input pins for all 1,024 binary patterns, verifies both parity equations and flips every source bit to test influence. The 120 source-bit and sink pairs contain 60 dependencies and 60 absent pairs. These labels describe combinational pin dependence for binary inputs. They make no claim about unknown or floating input states, UART transactions, or a defect in OpenTitan.

With a local copy of the pinned release, run `python3 check_oracle.py /path/to/opentitan/hw/ip/uart/rtl`. This also extracts the original register type and parity expression into a temporary testbench. A one-hot sweep of all 135 input bits checks the TX byte and bit 86 of the packed 127-bit register. The UART golden report checks this bit at both the register block boundary and its producing register output.

Run `svlens conn parity.sv --top parity_pins --format json -o out` for the report. Add `--trace parity_pins.u_inline_p.i` for fan-in or `--trace parity_pins.tx.q` for fan-out. The regression in `tests/test_conn_lane_dependencies.py` checks the report and both trace directions without requiring a simulator.

## Prefix logic with blocking updates

[prefix/prefix.sv](prefix/prefix.sv) exercises a four-bit recurrence, an
unrolled version, reversed indices, parity, later overwrites and a priority
encoder. [prefix/labels.csv](prefix/labels.csv) lists the contributing
source bits in each destination column. A dash means that no source bit
can change the result. The assignment to bit 2 in `overwritten` takes effect
after the original value has contributed to bit 3. The two passes in
`restored` cancel all off-diagonal dependencies.

Run `python3 prefix/check.py` with Icarus Verilog and vvp on PATH. For all
16 input combinations the checker flips each source and compares all four
outputs. The 128 labeled pairs comprise 68 dependencies and 60 controls.
These are binary combinational influences. The [TL arbitration probe](../opentitan/arbiter_paths/README.md)
checks comparable priority logic with state and reset in pinned modules.
