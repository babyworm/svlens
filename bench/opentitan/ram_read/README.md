# Earlgrey deep RAM read pins

This benchmark checks the direct path from each synchronous RAM deeper than
256 rows to its registered read output. The pinned RTL has **22 writable RAMs,
24 physical read ports and 28 writer-to-reader pairs**. The inventory comes
from RTL declarations and Yosys memory ports independently of the CDC graph.
It excludes the read-only ROM, downstream logic and transaction reachability.

## Sources and capture FFs

The 20 single-port RAMs use `prim_ram_1p.sv`. Each `mem` feeds its own
`rdata_o` on the rising edge of `clk_i`. The sixteen
[flash instances](../flash_write/README.md) include the 2,560-row info
memories at their physical depth. Main RAM has 32,768 rows of 39 bits. Retention
RAM and instruction RAM each have 1,024 rows of 39 bits. The OTP RAM has
1,024 rows of 22 bits.

SPI device and USB device use `prim_ram_2p.sv` under `u_memory_2p.u_mem`.
Their shared arrays contain 1,024 rows of 36 bits and 512 rows of 32 bits,
respectively. The two RTL processes give each array two graph sources,
`mem[a_addr_i]` and `mem[b_addr_i]`. Both refer to the same storage. Either
port can read a value previously stored by either process.

| Writer assignment | Capture assignment | Clock | Read address |
| --- | --- | --- | --- |
| A at line 70 | `a_rdata_o` at line 75 | `clk_a_i` | `a_addr_i` |
| B at line 85 | `b_rdata_o` at line 90 | `clk_b_i` | `b_addr_i` |

Line numbers refer to the generated `filelists/generated/top_earlgrey/prim_ram_2p.sv`.
Each contributes edges to **both** captures. The labels describe the array
output and its receiver. They make no claims about simultaneous collisions,
clock relationships, valid address sequences or CDC safety.

## Check the RTL reference

Follow the [Earlgrey setup](../README.md). Run from the repository root with
Python 3.10+ and Yosys with Slang. Reuse a matching flattened JSON if available.

```sh
p=bench/opentitan/ram_read
mkdir -p build/ram-read
yosys -m slang -p 'read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f; flatten; write_json -noscopeinfo build/ram-read/net.json'
python3 -B "$p/check_top.py" --net build/ram-read/net.json --csv build/ram-read/labels.csv
python3 -B -m unittest discover -s "$p" -v
```

[check_top.py](check_top.py) checks the writable memory inventory and matches
each read port to its RTL address wires in order, including the A and B ports
regardless of netlist order. This checks 291 address bits separately from the
DATA score. Yosys represents each read with an asynchronous memory port,
a mux and a rising-edge output FF. The checker binds each Q and D vector
and uses SAT to prove all 883 D bits for arbitrary binary inputs. When
`req_i && !write_i` holds, each D bit equals the selected memory column at
the same offset. Otherwise D equals the previous Q. The proof is local to
the read port and its FF.

The optional CSV stores a capture mask for each writer, receiver and source
column. A set bit gives a positive destination offset. All other offsets are
negative. Every physical row uses this same mask.

## Compare reports

Supply a `cdc_network.json` from `svlens cdc --network-json` or a
`cdc_report.html` with an embedded network. The optional earlier report
must use the same design and constraints.

```sh
python3 -B "$p/compare.py" after/cdc_network.json --before before/cdc_report.html --strict
```

The scorer transposes `source_repeat` onto the shared write-side decoder.
The half-open source interval encloses all copies. A repeated slice covers
`hi - lo - (count - 1) * stride` columns per copy. Aligned copies pair each
column with one output bit. Unaligned copies cover every destination in
the range. Integer row masks merge overlaps without allocating a pin per row.

The `port` counts fold rows onto each source column. The `storage` counts
also check every row offset. Per-writer counts cover 1,019 positive and
47,228 negative port labels, projected to 12,722,176 positive and 669,005,824
negative storage combinations. The `physical` counts merge both writer views
of a receiver. That gives 883 positive and 42,724 negative port labels, or
12,615,680 positive and 665,409,536 negative storage projections.
The two scores share evidence. A missing writer still fails the per-writer
check when the other writer covers the same physical port.

`--strict` exits 1 for missing pairs, unmapped pairs or any DATA mismatch in
the current report. `--require-complete` additionally rejects partial edges.
Control routes are excluded from the DATA score. The report need not expose
separate address pins.
