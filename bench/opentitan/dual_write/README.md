# Earlgrey dual-port RAM writes

This benchmark asks which registered outputs can change a write to either
port of the SPI and USB device RAMs. It also checks which data bits reach
each physical column. Its fixed inventory includes **39 positive and 29
negative FF pairs**. A whole missing edge remains in the denominator.
These labels concern functional connectivity on the write side. They say
nothing about CDC safety or protocol correctness.

| Writer | RAM geometry | Active FF sources | Inactive candidates |
| --- | --- | ---: | ---: |
| SPI A | 1024 rows × 36 bits | 10 | 0 |
| SPI B | 1024 rows × 36 bits | 8 | 13 |
| USB A | 512 rows × 32 bits | 10 | 0 |
| USB B | 512 rows × 32 bits | 11 | 16 |

## Derivation

The reference uses the [pinned Earlgrey checkout](../README.md) and its
flattened Yosys-Slang netlist. The two always blocks in the generated
`prim_ram_2p.sv` write `mem[a_addr_i]` and `mem[b_addr_i]` at lines 70
and 85. These assignments share storage. Each has a distinct write clock
and address input. The [read inventory](../ram_read/README.md) supplies
the RAM instance names and dimensions.

[check_top.py](check_top.py) binds the ten low-level write ports by address
wiring and rising clock, then checks that they cover every column once.
It follows the actual DATA operands, separating mux selectors from payload.
The two upstream asynchronous FIFO reads use four free words selected by
the original pointer wires. A source changes a write if changing its Q
bits alone can change the write enable, or change ADDR or DATA while both
copies write. Yosys SAT tests every FF group on a pair of identical
combinational cuts. It also checks all 136 physical enable lanes against
the request, write and mask signals. The pinned masks enable every column
on each write. Primary inputs remain independent of FF labels.

[labels.py](labels.py) records the source widths and masks independently of
the svlens graph. The FIFO word has 105 bits. Offsets 21 through 52 carry
its 32 payload bits. SPI adds one parity bit after each byte. USB preserves
the 32 input bits. The four upstream FIFO words have identical masks.
The expected projection covers 480 source-to-column pairs or 409,600
source-to-storage pairs across all rows.

A structural path through a shared read/write input can be inactive for
every write. For example, `hw/ip/usbdev/rtl/usbdev_usbif.sv` lines 182–187
select the write address when writing. The write signal also suffices to
assert request. Lines 255–257 use twelve endpoint buffer registers and
four read controls only for reads. They contribute 16 negative USB B
cases. The SPI B cut similarly excludes the read-only command branch and
transmit address producers. The independent SAT checks cover both groups.

## Reproduce the reference

Use Python 3.10 or newer and Yosys with Slang. Run from the repository
root after the Earlgrey setup. Reuse the same flattened JSON as the
RAM read benchmark when available.

```sh
p=bench/opentitan/dual_write
mkdir -p build/dual-write
yosys -m slang -p 'read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f; flatten; write_json -noscopeinfo build/dual-write/net.json'
python3 -B "$p/check_top.py" --net build/dual-write/net.json --csv build/dual-write/labels.csv
python3 -B -m unittest discover -s "$p" -v
```

The optional `--z3` check uses the Z3 executable and the AND/inverter
network produced by Yosys. It flips each source bit alone and checks
every reachable output bit. It fails on missing paths, unknown solver
answers or any disagreement with the stored masks. Both checks run with
undefined constants resolved uniformly to zero and uniformly to one.

```sh
python3 -B "$p/check_top.py" --net build/dual-write/net.json --z3 --csv build/dual-write/labels.csv
```

The CSV has 1,268 source offsets across the four writers. The least
significant set bit in a mask corresponds to the lowest numbered lane
present in that mask. `payload_hex` records operand paths. `enable` marks
write-enable influence. `active_address_hex` and `data_select_hex` record
changes between enabled writes. For example, toggling a FIFO pointer
can select a different data word without carrying payload. The separate
`bus_address_wires_hex` field records direct A-port address operands.
A one-bit change in the bus command can invalidate a write, so a direct
address wire can have an empty active-address mask.

## Compare graph exports

```sh
python3 -B "$p/compare.py" cdc_report.html --before earlier/cdc_network.json
python3 -B "$p/compare.py" cdc_network.json --require-complete --strict-control
```

The comparator accepts HTML and network JSON. `--strict` requires all
expected FF edges, no unexpected edges, exact DATA masks on every row
and no missing control source offsets. `--strict-control` additionally
rejects extra control offsets. `--require-complete` additionally rejects
partial mappings. Either extra flag implies the basic checks. Only the
current graph determines the exit status. Unlisted inputs appear under
`outside_inventory` for review and fail strict checks.

The graph combines address, enable and select as control. The comparison
therefore counts a control source offset once if present anywhere on
that writer. Individual address bit numbering is checked in the reference
and is outside the graph score. A conservative structural report may
include inactive paths and exceed the functional labels. The population
is limited to these write cones and these four ports.

Each FF and FIFO word is a free binary input at the observation point.
The proofs cover combinational dependence, with no assumptions about
reachable state, reset sequences, protocol validity, clock phase or
simultaneous writes. The two uniform choices for don't-care bits do
not cover every mixed resolution or four-state simulation. Storage counts
repeat a column mask on all rows and make no per-row reachability claim.
