# Earlgrey instruction cache write pins

This benchmark follows the four Ibex fill buffers through the instruction cache
write mux and the two SECDED encoders to both SRAM write DATA ports. A finding
on the right FF pair can still show the wrong payload lanes.

## Labels

Each fill buffer has two 32-bit writers. Each of the two 78-bit memory ports
receives a separate 39-bit codeword for each beat. [encoder.csv](encoder.csv)
lists the three parity positions influenced by each input. Bit `i` also reaches
position `i`. Add 39 to all four positions for the second beat.

The 16 directed pairs cover **39,936 port combinations**. There are **2,048
positive** and **37,888 negative** DATA labels. The inventory uses all four
buffers, both beats and both ways, including pairs missing from the analyzer.
Source offsets are relative to each 32-bit writer. Destination offsets start at
the low bit of the write port.

## Check the reference

Follow the [Earlgrey setup](../README.md) for the checkout and file list.
Run these commands from the svlens root with Python 3.10 or later, Icarus
Verilog and Yosys with Slang. Reuse a matching flattened JSON if available.

```sh
mkdir -p build/icache-write
yosys -m slang -p 'read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f; flatten; write_json -noscopeinfo build/icache-write/net.json'
p=bench/opentitan/icache_write
python3 -B "$p/check_top.py" --checkout /path/to/opentitan \
  --net build/icache-write/net.json --csv build/icache-write/labels.csv
python3 -B -m unittest discover -s "$p" -v
```

The CSV export is optional. The checker verifies the following independently
of svlens.

1. Icarus drives zero and each single-bit impulse through the checkout's
   `prim_secded_39_32_enc` and checks every output bit against the table.
2. The checker binds the fill buffer write masks, clocks and asynchronous read
   addresses in the flattened netlist. It follows individual DATA wires from
   the two SRAM writes back to the read ports, keeping mux selects separate.
3. Yosys SAT checks both write data values for arbitrary binary fill data and
   arbitration inputs. It also checks all eight writer enables and the SRAM
   enables. A one-hot selection and a single payload toggle witness each
   positive label. The proof excludes other payload influences at this cut.

The arbiter outputs, write requests and enables are independent cut inputs.
The check covers combinational payload influence with controls held fixed.
It does not establish whether a state is reachable, how the clocks relate,
or whether a CDC warning is valid.

## Score a report

Use the same top and constraints for both runs. Supply `cdc_network.json`
from `svlens cdc --network-json` or an HTML report with an embedded network.
The scorer needs only the report and the small label table.

```sh
python3 -B "$p/compare.py" after/cdc_network.json --before before/cdc_report.html --strict
```

The `port` counts fold the 256 memory rows onto the DATA pins. The `storage`
counts also check every row at offset `78 * row + write_lane`. These
10,223,616 projected combinations reuse the same port labels. A missing row
can lower the storage score without changing the port score. Control paths
are outside the DATA score.

`--before` adds the earlier score, the count of partial pairs now fully mapped
and the numbers of true and false pins added or removed. Each issue gives the
FF names and the first differing offsets when available. `--strict` exits 1
for missing, partial or unmapped pairs or any payload mismatch in the current
report. Invalid tables, duplicate bindings and malformed ranges are errors.
