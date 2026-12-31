# Dynamic storage writes

An indexed write can select either word while individual input bits still reach only their own lanes. Each of the 16 designs in [write_cases.py](write_cases.py) writes one four-bit word in an eight-bit register or memory. Four layouts cover packed and unpacked declarations in ascending and descending order. The words combine a constant at either end, a selected payload or a mux that reuses one data bit.

[Column reads](orientation/README.md) use a fixed address bit to exclude
reset fields or alternating columns. [Port connections](../../../conn_arrays/columns/check_columns.py)
check both trace directions for the same read addresses.

## Replay

Run from this directory with Python 3.10 or later, Icarus Verilog (`iverilog` and `vvp`) and Yosys with Slang on PATH. The checker needs no svlens executable.

```sh
python3 -B check_writes.py
```

`cases()` yields `(name, rtl, pins)`. Each source in `pins` maps to a set of `(source_offset, flat_offset, role)` triples. Offsets start at the least significant bit of the packed value. The rightmost declared word occupies offsets 0 through 3. The flat assignment specifies the order explicitly for unpacked arrays. A missing offset pair denotes an absent dependency. An empty set keeps the unused source in the evaluation.

The six source bits are `d[2:0]`, `idx`, `en` and `sel`. Across 768 source-to-storage pairs, 104 are data paths, 288 are control paths and 376 are absent. The checker also repeats every design with `separate_sources(rtl)`, which splits the three data FFs into scalar declarations. It compares the complete results and counts each logical design once.

## Evidence

Icarus clocks each launch combination into the actual FFs. The testbench deposits each possible prior value into the unreset storage, checks the value at `flat`, then samples the next rising-edge update after nonblocking assignments settle. Toggling one launch bit while holding all other bits and the prior word fixed establishes binary influence. There are 64 × 256 snapshots per implementation, or 524,288 captures overall.

Yosys maps the original RTL to single-bit gates. The checker walks each storage D pin back to the launch Q pins. A path through a mux select has role `control`. Operand paths have role `data`. The checker evaluates the gates on all snapshots, compares each D bit with Icarus and rejects any discrepancy between structural support, functional influence and the supplied labels.

**The prior storage value matters.** For `packed_low`, a selected write clears bit 0. With that bit initially one, toggling the enable chooses between holding one and writing zero. A zero-only initial state hides 48 real control dependencies across the suite. An all-ones initial state hides 16. These results describe one binary update. They make no assumptions about reset reachability, physical timing or CDC safety.

## Mask loops on a runtime address

[The Ibex data bank](../../../opentitan/icache_write/README.md) uses a
one-iteration mask loop. The word address is a signal. Its column
expression is constant during each iteration. Even one pass can expose
a spurious connection from every input bit to every stored bit.

`masked_writes()` checks one, two and four mask groups, both row
directions and forward or reversed input groups. Ten designs give 60
data, 160 control and 260 absent pin pairs. A zero-only initial state
misses 40 control paths. `shared_controls()` adds three designs in which
one FF both selects a data input and gates the entire write. Their 24
data, 72 control and 48 absent pairs also check the constant column.
Each design uses both vector and scalar launch registers. Run
`check_writes.py` to compare all 16,384 launch and prior-state
combinations per implementation with the mapped Yosys network.

The graph can describe a common gate across all rows with one interval.
When a narrower path repeats an already covered control dependency, check
its RTL example in the first row. Separate column masks must keep the gaps
between their destinations.

## Fixed address bits on writes

The checker scores `column_writes()` separately. In six designs the enable
chooses which of two data bits to write. Each bit can reach four of eight
destinations. A constant in the low, middle or high address position
selects those destinations for both declaration directions. The third data
bit is an absent source. The two variable address bits and the enable can
each change every destination, depending on its previous value.

These 288 pairs comprise 48 data paths, 144 control paths and 96 absent
pairs. Both launch layouts cover all 16,384 states in each design, for
196,608 captures checked against Yosys.

## A full word at the trace limit

Run `python3 -B check_pressure.py` with Icarus. The 4,032, 4,096 and
4,160 two-bit copies in each word straddle the value projection limit.
The enable combines a reduction with source bit zero. The source must
keep both its positional data and its control role. Each case exercises
all 128 launch states against two alternating prior storage patterns.

A complete two-row write of 4,096 copies has 8,192 data mappings and a
single source control interval. The address and the enable FFs have
separate control intervals. At 4,160 copies the source is still sampled
and must be marked partial. The address and enable evidence is complete.

[Indexed field writes](fields/README.md) cover disjoint memory rows
and columns feeding two independent two-stage receivers. The labels
test the identity of storage pins separately from bus coherence.

## Masked writes near the expansion limits

Run `python3 -B check_ram_limits.py` with Yosys and the Slang plugin.
Each of the first nine lines gives the number of two-bit groups, memory depth, guard repeats,
present pairs and absent pairs. The nine fixtures contain 254,008 present
and 4,061,716 absent source-to-storage bit pairs. Repeating a guard leaves
the intended behavior unchanged. These are correlated stress tests.

Each data bit drives just its column in every selectable word. Mask bit i
controls columns 2i and 2i+1, and each address bit controls all columns.
The independent check follows launch FF pins to the active memory write
ports. Only valid word addresses contribute storage pins.

The route regression checks exact data and control at 4, 8 and 16 groups
with 256 rows, at 2 groups with 257 rows, and at 256 groups with two rows
and one or 13 guard terms. At 17 groups with 256 rows, 257 groups or 14 guard terms, it
requires an explicit partial trace, the limiting resource, the write site
and coverage of every potential source. All nine designs must report
three asynchronous crossings. Coarse dependencies in partial
cases do not count as exact matches.

The six `deep` lines include group width, loop syntax and packed order
before the two pair counts. They cover direct and loop writes to 512,
513, 2,560, 4,096 and 65,536 rows. Each uniform column range must
describe every word with one record. An address that fixes a row bit
or cannot reach the upper half must never receive that representation.

Run `python3 -B check_ram_joins.py` to independently check the two
synchronizers and downstream FF pins, including reads from the first,
middle and final rows. A join needs a shared input bit at a receiver.
A mixed pair writes one static address and one dynamic address in
opposite branches. The write enables select one branch at a time.
The two paths share a receiver bit only when their columns match in
the static row. The first and second synchronizers exchange which
one feeds the fixed row. Both orders must name the same destination.

The reset controls write one or two source bits into the middle of
each four-bit word. When only one source bit resets asynchronously,
only that bit and its copied column should appear in the warning.
Yosys with Slang warns that the other bit lacks an asynchronous load.
The independent check confirms the split into two FFs.

The runtime reads in `check_ram_joins.py` exercise a word copy, an XOR
reduction and a join with one of two selected columns. Both the direct
read and its wire alias must give the same results at depths 256, 257,
512 and 65,536. The reduction joins both inputs. A word copy preserves
the separate columns. Sixteen further cases use 1,024 and 65,536 rows.
Half of these permit a join. In the other half a fixed read address bit
or the selected column prevents the two synchronizer outputs from
meeting. The pin checker follows both FF chains and the final XOR.

Run `python3 -B check_ram_reads.py` with Yosys and Slang to check
independent RAM-to-RAM addresses, the read and write pin order of both
ports of a shared RAM and the source columns of a reset-domain warning.
Each port can read previous writes from either clock. The test excludes
any guarantee about concurrent writes to the same address. In the
reset case, all 257 four-bit registers clear asynchronously and only
bits 2 and 1 feed the two-bit receiver.

The split-writer cohort has 72 circuits. The two write enables cover
disjoint nibbles on different clocks. The capture clock matches the
upper writer. A four-bit read of bits 7 through 4 must have no
asynchronous RAM input. Reading 5 through 2 or 3 through 0 must expose
the lower writer. Both declaration orders, direct and aliased reads,
fixed and dynamic addresses, and depths 256, 257 and 512 are included.
The read and write labels come from Yosys memory masks and FF pins.

Twelve additional circuits write synchronized data to bit 3 and a
constant to bit 2. Reading bit 3 into the XOR with a second synchronizer
must report a join. Reading bit 2 must leave the two paths separate.
The second read variant inserts a register before the XOR.

The 24 unrestricted and 16 even-row selections combine a variable
RAM address with a second selector inside the word. The reference follows the RAM output through
the Yosys shift or mux pins for both selector values. Disjoint, overlapping,
downward and single-bit reads must preserve both control sources and
match the DATA pins of an equivalent wire alias. The graph regression
limits the separate data-hold search to 64 steps. These labels cover
structural dependencies only.

The six fixed-bank controls reduce the fixed array index and looped
part-select in Earlgrey's `hw/ip/kmac/rtl/kmac.sv` to byte enables.
The receiver writes one entire register at a fixed row address. Its
per-byte update may use the matching input byte or reuse one input
byte. The independent check follows each enable and its two mux arms
from the previous Q and the launch payload to the D pin.

Run `python3 -B check_ram_addresses.py` for 138 row-selection cases.
In 48 of the first 90, at least 512 rows are possible and an address
bit is fixed. An unrestricted depth of 1,024 must yield 8,192 data
pin pairs. With its low address bit fixed, only 4,096 remain.
A Yosys memory read's address vector gives all reachable row numbers
by varying its distinct input pins and preserving constants. Narrow,
even, odd, middle-bit, quarter-bank and literal addresses are checked
in both index orders, directly and through one or two continuous drivers.
The last 48 cases fix two address bits in different assignments. Each
intermediate slice must keep the previous fixed bit at the correct
position. Each index evaluation allows 128 successful lookups of a
nested driver or field. Unknown inputs remain unrestricted. Test controls
cover sequential, delayed, multiply driven and conditionally unrestricted
addresses both directly and inside a second slice.

The same checker also varies the read address of a bank with four
independent one-bit writers. Odd rows use clock A. Even rows and the
receiver use clock B. Padding the declaration to 512, 1,024 or 65,536
rows cannot introduce another source. Yosys checks each address,
clock, DATA and D pin. Icarus verifies all 32 combinations per design.
The variants also split and reassemble the index bits using both packed
declaration orders. Across 80 designs, 160 of 320 FF pairs are connected
and 80 cross clocks. Count all FF edges, including those with no recorded
bit map.

Run `python3 -B check_port_writes.py` to verify 37 shared read/write
port cases. The USB RAM shares the request and address paths across reads
and writes. Here two one-bit storage cells model a smaller port. Icarus
enumerates every binary assignment to seven launch bits and both prior
storage bits for each circuit. A launch FF can affect a write if changing
only that bit changes either stored value after the clock edge. This
gives 145 live and 114 inactive FF pairs over 18,944 clock sequences.
Repeat with all seven inputs packed in one FF and check each source bit
against both storage bits. Check DATA and control separately. Twin RAMs
use the same signals under independent enables in both instance orders.

The controls include separate instances of the same module, disjunctive
and conjunctive enables, a separate address selector and a read address
also used as data. An input that is irrelevant to one write may still be
needed in another cone. These labels test write connectivity and leave
data-hold timing and unknown values outside the experiment.

A second set of 27 positive paths per representation carries either address, data or request
through a latch or delay. Change only one earlier read bit, close the
latch, then write identical inputs. The final two storage bits must
differ. The address mux also has a current use as a data operand. Caching
the read and write as one visit can hide the earlier value. The paired
controls with a default assignment or a fully unrolled loop exercise
purely combinational paths.

Add `--yosys` for 18 bounded SAT checks on nine synthesizable latch
variants. They use `read_slang`, memory mapping, `clk2fflogic` and eleven
time steps with zero initial state. Delays and incomplete `always_comb`
blocks are simulation-only stress cases. The 54 positives have no
labelled negatives and are scored separately.

## Which RAM writers can reach a read

Run `python3 -B check_ram_writers.py` with Yosys, Slang and Icarus.
The 64 circuits fix a low, middle or high address bit on two writer clocks.
Port A writes one fixed row or a group with that bit set. Port B writes
rows with the bit clear and captures the selected word. The read address
either selects A or excludes it, directly or through a wire. Yosys checks
the address, data, clock and enable pins. The 256 simulation samples use
a shared row in the selected group and toggle both data inputs. Unwritten
rows in the fixed-writer cases have no expected value. The route checks
compare the full incoming FF set and `Ac_cdc01` sources in both modes.

Another 32 designs write even-low and odd-high columns on clock A.
Clock B writes the complementary row and column pairs. Both a fixed
address and a variable address exercise each of these four choices,
directly and through a word wire. Yosys checks which two column enables
each port drives. The 512 Icarus samples cover every input combination
at the first row of each group. The graph must retain one writer and
the matching Q pin in every reachable row.

The 48 paired-write designs combine two partial writes to opposite
columns of different row groups. Clock B writes the complementary
columns. Each address can be fixed or vary over 512 reachable rows.
An extra full-word write to a separate row group puts all targets of
one clocked block on a shared FF node. The test also reverses the read
order and the unpacked array bounds.

Yosys checks every capture D pin against the memory read data, the
enabled write columns and independent address pins. Icarus checks
1,920 input combinations at the first row of each group. Of 240
captures, 120 take data from clock A and require Ac_cdc01. The other
120 take data only from clock B. The checker compares all incoming FF
clocks and alarms. These are structural reachability labels. A variable
read can also select an unwritten row, whose value is unspecified.

Also compare all 37,032 reachable Q pins to the capture D pins in these
48 designs. A fixed partial writer with its own two-bit FF uses local bit
1. Writers covering the full array use the declared row order and the
selected packed column. One compatible write can narrow a regular read
to a smaller row group. A separate test uses either or both halves of
a 512-row group. Both write orders must keep every reachable source pin.
Multiple matching writes or a nonuniform intersection can still produce
a conservative pin map outside this matrix.

Repeat every design with a dynamic write address through one wire and
through a selected field of a wider wire. The eight designs with only
literal writes are omitted in each additional run. Each spelling has
40 designs and 208 receiver FFs, half on the writer clock. Yosys checks
the original address and enable pins. Icarus verifies 1,792 samples
per spelling at row offsets 0 through 3. Check all 37,000 source pins
against the direct form in each run.

The regression also checks delayed assignments, multiple drivers
including one from a child, registered addresses, a selectable bypass,
unknown bits and signed wires. A single fixed wire can restrict which
rows are reachable. The ambiguous cases keep both candidate rows.

## Intersections of independent read and write addresses

Run `python3 -B check_ram_overlaps.py` with Yosys and Slang. The 160
direct-address cases cross ten write patterns with eight read patterns
and both declaration orders of a 2,048-row RAM. Each address bit is a
constant or a separate bus pin. Two patterns write complementary halves
in opposite orders. Yosys checks each address bit, the write clocks,
enables and data lanes, and the connection from memory column 3 to the
receiving D pin.

A row contributes one data pin if its address matches the read and at
least one write. Launch and capture addresses are independent. The
rightmost declared row starts at offset zero. These labels describe
structural reachability and make no timing or initial-state claims.
There are 100 live pairs with 45,056 Q pins and 60 absent pairs.
The route tests compare the Q pins, destinations, RTL paths and
`Ac_cdc01` results.

The 32 overlapping-write designs cover partial overlap, containment,
equality after restricting the read, three writers, multiple read
groups and disjoint reads. Both write orders and both declaration
directions must give one copy of each of the 19,712 reachable Q pins.
Four pairs have no incoming edge. The other 28 require one edge each.
These labels describe the stored Q bit. They do not identify the
winning input data port when simultaneous writes hit the same row.

Twelve additional designs pass the read through a wire. An even-address
write and a write with address bit 1 clear reach 768 of the 1,024 rows
in a high-half read. No row with both low bits set can reach this
capture from the writer. Other examples include three disjoint writes
and a 256-group projection from two overlapping writes. When a split
would exceed the 256-group budget, the checker accepts either an exact
map or the original read range. The tests cover overflow during mask
subtraction as well as overflow while mapping the remaining masks to
pins. Neither may leave a partial union.

Eight designs repeat a 256-group read from one or two writers, directly
or through distinct wires. Fifteen reads fit the 4,096-origin budget.
Sixteen reads plus address inputs exceed it. The retry must retain
every capture bit and its original path.

## Sharing the budget across uneven read groups

The six `uneven()` cases use addresses where some groups require more
than an equal share of the 256 available lanes. The first five need
160, 188, 234, 240 and 224 slots when counted across the whole read.
An inactive group still costs one slot. The last would take 320 slots.
It keeps the original read map, including all 1,856 reachable Q pins
and 192 conservative pins. Testing both declaration orders, directly
and through wires, gives 24 designs with 40,960 reachable Q pins.

Four more designs repeat the 234-slot read. Two groups are inactive,
leaving 232 data lanes. Sixteen copies and their address inputs fit
within 4,096 origins. Seventeen do not. All 17 outputs must retain the
previous 118-lane map in that case. Only the six groups that exceeded
their equal shares remain broad. The route tests also reuse one read
as a data input, a mux control, an enable and a repeated bit. Masking
that read with zero must remove the blocked edge.
