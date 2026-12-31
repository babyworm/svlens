# Earlgrey flash write pins

This benchmark checks **32 directed source-to-RAM pairs** on 16 physical
memories. Each bank has a two-entry command FIFO and a registered 76-bit read
result. Both can supply the eight RAMs in that bank. [labels.py](labels.py)
enumerates this population from the pinned RTL independently of the CDC
network. A missing source, memory or edge remains in the score.

## Label boundaries

Each FIFO entry is 101 bits. Entry offsets start at 0 and 101. The low 76 bits
carry program data. During a program write, bit `i` of the selected entry's
payload and bit `i` of `rd_data_q` feed the same bit of a 76-bit AND. Lanes
0 through 63 feed the data RAM and 64 through 75 feed the metadata RAM in
each partition. An erase writes all ones. Every write mask is tied high and
each memory has one full-word write port.

The FIFO address field occupies offsets 79 through 94 in each entry.
`mem_addr` is the 16-bit sum of this field and the low 16 index-counter bits.
The main RAMs receive all 16 result bits. Each info RAM receives only the low
12. The address score checks whether each original address bit has a control
route to every write lane it can select. It excludes partition selection, FIFO
pointers and other control fields. The graph cannot distinguish individual
ADDR pins within a control route. SAT verifies their order and arithmetic.

Each bank has two main RAMs of 65,536 rows and three info partitions with
two RAMs each. **All info RAMs use 2,560 physical rows** in
`prim_generic_flash_bank.sv`. Only row offsets 0 through 2,559 count.
The 12-bit address also encodes values 2,560 through 4,095 outside the arrays.
The nominal info sizes in `flash_ctrl_pkg.sv` are 10, 1 and 2 pages of
256 words. These controller limits are outside the physical wiring score.

The DATA universe has 1,824 positive and 167,200 negative port combinations.
The address-control universe has 15,808 positive and 3,648 negative port
combinations. The scorer also checks every physical row, which gives
33,386,496 positive DATA projections and 346,783,744 positive address
projections. These projections reuse the same port labels.

## Validate the reference

Follow the [Earlgrey setup](../README.md). Run from the svlens root with
Python 3.10+ and Yosys with Slang. A matching flattened netlist can be reused.
The CSV export is optional.

```sh
p=bench/opentitan/flash_write
mkdir -p build/flash-write
yosys -m slang -p 'read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f; flatten; write_json -noscopeinfo build/flash-write/net.json'
python3 -B "$p/check_top.py" --net build/flash-write/net.json --csv build/flash-write/labels.csv
python3 -B -m unittest discover -s "$p" -v
```

[check_top.py](check_top.py) verifies named FF outputs, clocks, RAM sizes,
write masks and DATA and ADDR slices. It extracts the combinational fan-in of
all eight write ports in each bank. Yosys SAT checks DATA for program and erase
writes, address arithmetic, FIFO selection and all EN bits for arbitrary binary
cut inputs. A nonempty FIFO can select either slot. Holding the other AND input
high exposes each payload bit. Setting the index to zero allows every physical
row at this cut. These checks do not prove transaction reachability, controller
permissions or CDC safety.

CSV bit zero denotes write lane zero. A zero mask means no route in that role.
An empty address mask marks a source offset outside the address population.

## Compare network reports

Use `cdc_network.json` from `svlens cdc --network-json` or an HTML report with
an embedded network. Supply `--before` only for the same top and constraints.

```sh
python3 -B "$p/compare.py" after/cdc_network.json --before before/cdc_report.html --strict
```

The `port` score folds all rows onto their write lanes. The `storage` score
checks each projected row independently. For a repeated route, the half-open
destination interval encloses all copies. The width of each copy is
`hi - lo - (count - 1) * stride`. Aligned copies map source bits one-to-one.
Other copies map each source bit to all columns in the copy. The scorer merges
overlaps using integer row masks, including split and strided ranges.

`--strict` exits 1 for any wrong DATA or address projection, missing pair or
unmapped edge in the current report. `--require-complete` also rejects partial
edges. Issues include the first differing source offset, row and write lane
for each mismatch type.
