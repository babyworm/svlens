# Which SPI filter bit reaches each receiver lane?

At the seventh serial beat, OpenTitan captures two filter bits. For
prefix `r`, the receiver takes bits `2*r` and `2*r+1` in that order.
Each of the 256 configuration FFs can reach exactly one of the two D
pins. Scoring just the FF names would miss a swapped or extra lane.

## Standalone experiment

[filter.sv](filter.sv) is an original two-clock reduction. It exposes the
stored bank as `cfg_q` so that even unused launch FFs survive optimization.
It replaces the serial shift register and counter with inputs `opcode_d`
and `cmd_7th`. The [checker](check_filter.py) also generates two controls.

| Case | First selected bit | Connected pairs | Absent pairs |
| --- | --- | ---: | ---: |
| `aligned` | Twice the low seven opcode bits | 256 | 256 |
| `odd` | Twice the low six bits plus one | 128 | 384 |
| `spaced` | Four times the low six bits plus two | 128 | 384 |

`odd` reverses lane parity and uses only bits 1 through 128. `spaced`
keeps just the high pair of every four-bit group. No case reads beyond
the bank. All labeled paths from these FFs carry data.

Run from the repository root with Python 3.10+, Icarus Verilog and Yosys
with Slang. No OpenTitan checkout or svlens binary is needed for this run.

```sh
python3 -B bench/opentitan/spi_filter/check_filter.py
```

Icarus launches each one-hot bank value and captures all 256 opcode
values, including both values of the ignored high bit. It checks 65,536
captures per model, plus reset and disabled updates. The verifier compares
the full opcode mask per source and receiver, so moving a row while
preserving parity is detectable. It runs the original RTL, the emitted
Verilog after `proc`, and the mapped Verilog after `techmap` and optimization.
A separate pin walk checks each synthesized model. Before mapping it
follows the constant bits in the shift amount. After mapping it traces
individual mux inputs from each D pin. The enable moves from a feedback
mux to the receiver FF enable. The data labels stay unchanged.

## Original Earlgrey pins

The pinned revision is [OpenTitan ed044fc](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355).
The [existing CSR inventory](../hold_discovery/README.md) checks the
source hashes and all subregister indices. In
[spi_device.sv](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/spi_device/rtl/spi_device.sv#L362-L368)
the parent assembles the configuration bank in index order and connects
it to the passthrough block at line 862. The
[receiver](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/spi_device/rtl/spi_passthrough.sv#L497-L518)
uses a fixed zero as the low bit of its base index.

```python
from bench.opentitan.spi_filter.check_filter import STEM, cases, top_labels

sources, sinks, paths = top_labels()
for name, rtl, labels in cases():
    print(name, len(labels["cfg_q", "cmd_filter"]))
```

`top_labels()` returns widths and sets of (source bit, destination bit,
role) triples relative to `top_earlgrey.` plus `STEM`, which is
`u_spi_device.`. For index `i`, the source
`u_reg.u_cmd_filter_<i//32>_filter_<i>.q` has one data path from bit 0
to bit `i % 2` of `u_passthrough.cmd_filter`. The opposite lane is absent.

To check the original circuit, supply the pinned checkout and an existing
flattened, indented Yosys-Slang `write_json` file from the
[Earlgrey setup](../pinmux_outputs/README.md). The optional reader uses
the standard Yosys indentation to index drivers without decoding the
whole design. The reference run used Yosys 0.72+34 (`f91aacab1`) and
Icarus 12.0.

```sh
python3 -B bench/opentitan/spi_filter/check_filter.py --checkout bench/opentitan/.ot-src --net /path/to/net.json
```

[check_top.py](check_top.py) follows both receiver D pins through the load
mux and indexed selection. It traces all 256 data bits through buffers
to distinct CSR FFs. It also checks the address against the opcode FFs
and serial input pad, and the load signal against the counter comparison.
Only the selection and feedback cells are remapped. Their 256 scalar
muxes preserve every data pair. A SAT check compares this cut against
128 constant slices for arbitrary binary bank contents, prefix, load
enable and prior receiver value.

This experiment establishes direct pin connectivity. Configuration
stability during a transaction, metastability and physical timing require
separate evidence. See [hold_discovery](../hold_discovery/README.md) for
the accepted-write and frozen-configuration experiments.
