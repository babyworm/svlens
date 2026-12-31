# Earlgrey masked RAM write pins

This benchmark checks structural DATA routes to two `prim_ram_1p` instances.
It scores all source offsets against all write lanes in **98 fixed pairs**.
The two memories were selected after observing a mapping change. The inventory
in [labels.py](labels.py) expands RTL declarations independently of any report,
so absent nodes and edges still count. This targeted regression sample cannot
estimate precision or recall across the SoC.

## Population and labels

The 312-bit, 128-row `u_otbn.u_dmem.u_mem.mem` receives 97 pairs.

* `otbn_rf_bignum_ff.sv` splits each of 32 rows into two 156-bit writers.
  Each of the 64 sources reaches its own half at the same lane offset.
* `otbn_rf_base_ff.sv` has 31 register writers of 39 bits. Row zero is
  hardwired. Bit `i` reaches lanes `39 * k + i` for `k` from 0 through 7.
* `otbn_stack.sv` contributes one array of eight 39-bit rows. Each row
  can feed the asynchronous read. Its lanes follow the same 39-bit rule.
* The `u_sm1_40` request FIFO contributes one array of two 106-bit slots.
  Offsets 22 through 53 within each slot reach the corresponding data bit
  and three parity bits from [encoder.csv](../icache_write/encoder.csv)
  in each of the eight 39-bit lanes.

The 32-bit, 21-row `u_flash_eflash.u_flash.u_cfg_ram.mem` receives the
remaining pair from the `u_sm1_32` request FIFO. The same 32 offsets per
slot reach lanes 0 through 31 directly. Both FIFOs use `prim_fifo_sync.sv`.
The other FIFO offsets are negative **for DATA only**.

There are 24,264 positive and 3,638,224 negative write-port combinations.
Each CSV row gives the complete DATA mask for one local source offset.
Bit zero denotes the low write lane. A zero mask retains a source offset
with no payload connections. The scorer also checks every storage offset
`width * row + lane` separately. The 3,098,944 positive and 464,973,632
negative storage projections reuse the port labels.

## Verify against RTL

Follow the [Earlgrey setup](../README.md) for the pinned checkout and file
list. Run from the svlens root with Python 3.10+ and Yosys with Slang. Reuse
a matching flattened netlist when available. The CSV export is optional.

```sh
p=bench/opentitan/masked_ram
mkdir -p build/masked-ram
yosys -m slang -p 'read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f; flatten; write_json -noscopeinfo build/masked-ram/net.json'
python3 -B "$p/check_top.py" --net build/masked-ram/net.json --csv build/masked-ram/labels.csv
python3 -B -m unittest discover -s "$p" -v
```

[check_top.py](check_top.py) binds named FF writers, clocks and the stack read.
It traverses DATA inputs of gates back from `wdata_i`, keeping mux selects out
of the score. It rejects missing writers, unexpected gates and mismatched masks.
This structural check allows every dynamic selection. It does not prove
simultaneous sensitization, legal transactions, reachable addresses or CDC safety.

At each RAM boundary the checker matches the rising clock and each address
wire to the actual Yosys memory port. It also checks the outer DMEM wrapper
wires. Yosys SAT proves active DATA lane order and the entire EN vector for
arbitrary binary RAM inputs. Each of the eight 39-bit writes requires request,
write and all 39 mask bits. The configuration RAM has 32 single-bit writes
with masks tied high. These proofs apply only from the RAM inputs to the
40 write ports. Inactive DATA lanes may be unspecified when EN is proved low.

## Score a report

Use `cdc_network.json` from `svlens cdc --network-json` or a `cdc_report.html`
with an embedded network. Both runs must use the same top and constraints.

```sh
python3 -B "$p/compare.py" after/cdc_network.json --before before/cdc_report.html --strict
```

`--strict` exits 1 for any missing pair, unmapped pair or wrong DATA bit in
the current report, including a missing storage row hidden by the port union.
`--require-complete` additionally rejects edges marked partial. A partial edge
can still have all the correct DATA bits. `--before` adds the earlier score,
true and false DATA additions and removals, and changes to control projections.
Control changes measure differences between reports without assigning control
ground truth. Each DATA mismatch includes the pair and first differing offsets.
