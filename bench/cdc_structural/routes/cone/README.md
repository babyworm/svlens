# Endpoint dependencies in a combinational loop over array indices

[cone.sv](cone.sv) updates two packed records in a procedural `for` loop.
The loop runs over fixed indices. Each iteration writes only its own
record. The receiver reads the pending bit of one record.

The four independent launch FFs use `src_clk`. Slot 0 has ready bit
`a_q` and pending bit `b_q`. Slot 1 has `c_q` and `d_q`.
The receiver `first_q` uses `dst_clk`. Its next value depends on the
OR of the two inputs shown below.

| SLOT | CROSS | Ready input | Pending input |
| --- | --- | --- | --- |
| 0 | 0 | a_q | b_q |
| 1 | 0 | c_q | d_q |
| 0 | 1 | c_q | b_q |
| 1 | 1 | a_q | d_q |

With `GUARD=0` the two inputs drive data. With `GUARD=1` they enable
a write of one, otherwise the receiver holds its previous value.
The other two launch bits are absent in each case. Changing `CROSS`
exchanges only the ready bits, so dropping every path from the other
slot would lose a real dependency.

## Run

From the repository root, use Python 3 and Yosys with the Slang plugin.

```sh
python3 -B bench/cdc_structural/routes/cone/check_cone.py
```

[check_cone.py](check_cone.py) loads the eight configurations from
[labels.csv](labels.csv). Its `cases()` generator yields `(name, rtl, expected)`
without invoking Yosys. Each expected dictionary maps a local launch FF
name to `data`, `control` or `absent` at `top.first_q`.

The checker verifies the launch inputs, clocks and distinct FF outputs
after Yosys lowers each circuit to single-bit gates. It traces the receiver
D pin through a possible feedback mux to the OR inputs. An active launch
has a witness with the other OR input and the current receiver bit zero.
There are 8 data, 8 control and 16 absent pairs. Score the displayed graph
and the final warning severity separately. An informational finding can
still have an irrelevant path in the graph.

## Origin and limits

This original reduction follows the per-endpoint pending-bit update in
lowRISC OpenTitan revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`,
`hw/ip/usbdev/rtl/usbdev.sv` lines 481–486. In that block the two fields
use the same index. The reduction uses two endpoints, separate launch
and capture clocks, and independent state bits. It adds the swapped
ready inputs and conditional writes as controls. The labels describe
one-step dependencies in these circuits. They do not establish a USB
clock crossing or a data-hold violation in the chip.

## Command slots read in a loop

[check_windows.py](check_windows.py) follows the command lookup in
`hw/ip/spi_device/rtl/spi_cmdparse.sv` lines 157–170 of the same checkout.
It generates every nonempty contiguous interval of four slots, in both
orders. One implementation tests a slot in an if statement. The other
accumulates the OR of the selected bits. These give control and data
paths respectively.

```sh
python3 -B bench/cdc_structural/routes/cone/check_windows.py
```

Icarus replays all sixteen source assignments on each of the forty
circuits. The checker compares each capture with the expected mask
and flips each launch independently to classify 80 live and 80 absent
pairs. The [real-design inventory](../../../opentitan/mux_projection/README.md#fixed-inventories-for-usb-and-spi)
checks the full 16-slot SPI decoder and twelve USB endpoints separately.
