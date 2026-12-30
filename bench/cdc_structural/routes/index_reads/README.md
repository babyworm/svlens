# Indexed reads across clock domains

These 36 circuits read two or three bits from a seven- or eight-bit
payload. They cover both packed declaration directions, both indexed
part-select operators, nonzero lower bounds, holes and overlapping
windows. Each circuit has a packed and a scalar launch variant.
The second variant makes an unrelated source visible as a separate FF.

[labels.csv](labels.csv) gives the start of each captured window for
binary addresses 00 through 11. Offsets count from the rightmost packed
bit in either declaration order. For a start of 1 and width 2, q[0]
receives payload offset 1 and q[1] receives offset 2. In the scalar
variant the sources are p0 through p6 or p7 and a0 through a1.

[check_reads.py](check_reads.py) exposes `cases(split=False, view="settled")`.
It yields a name, standalone SystemVerilog and per-source sets of
`(source offset, q offset, role)`. The three views label the same 827
candidate pins per layout. Count one layout and one view at a time.

| View | Data | Control | Absent | Criterion |
| --- | ---: | ---: | ---: | --- |
| `settled` | 186 | 93 | 548 | A single launch bit flip changes a captured value |
| `slang` | 208 | 93 | 526 | A mapped path survives Yosys `read_slang` |
| `native` | 255 | 93 | 479 | A mapped path survives Yosys `read_verilog -sv` |

The two extra columns list mapped-only payload pins as `i>j` from source
offset i to q offset j. In `odd`, both frontends select only starts 1 and
3. In `carry`, the native frontend lowers the address through addition
and subtraction. The resulting mux tree retains starts 0 and 3 as well
as the two observable starts 1 and 2. In `repeated`, one address bit
drives two select inputs. Starts 1 and 2 are impossible after signals
settle, yet their pins reach both mapped circuits. A physical path can
depend on synthesis choices. These views do not establish a timing or
metastability failure.

Run from the repository root with Icarus Verilog, Yosys and the Slang
plugin on PATH.

```sh
python3 -B bench/cdc_structural/routes/index_reads/check_reads.py
```

For each layout, Icarus 12.0 exhaustively replayed 34,304 binary launch
vectors in the RTL and in each mapped design. Each input flips in
isolation against every companion input. The checker also walks mapped
receiver D pins through gates to source Q pins, checks the clocks and
distinguishes mux data from controls. The reference used Yosys 0.72+34
(`f91aacab1`) with `proc; opt -full; techmap; opt -full`. All windows
are in bounds. Signed addresses and X/Z behavior are outside this set.

## Systematic address combinations

[sweep.csv](sweep.csv) covers 272 configurations of the
packed generator. Some coincide with the examples above. Keep the
two populations separate. Each 2- or 3-element read uses one of five
pairs of bounds, both declaration orders and both directions. For each
choice of one or two independent address bits, [sweep.py](sweep.py)
enumerates the fixed bits and requires every launch to be in bounds.

The sweep has 6,282 candidate Q/D bit pairs. Each model executed 235,008
binary captures. Across the 272 designs, 766 control paths are common
to all three views. The 1,532 payload pins active in binary simulation
match the Slang pin walk. The native reader retains another 774 data
paths across 114 designs. Yosys 0.71+50 (`583f380c6`) and 0.72+34
(`f91aacab1`) produced the same reference CSV. To regenerate the table
with the local toolchain, run the following from the repository root.

```sh
d=bench/cdc_structural/routes/index_reads
out=$(mktemp)
python3 -B "$d/sweep.py" > "$out"
diff -u "$d/sweep.csv" "$out"
```

## Scoring

Use the frozen labels for fast checks. The scorer invokes svlens once
per design and compares the same observed graph to all three views.
Add `--extended-checks` to run the second analysis mode.

```sh
d=bench/cdc_structural/routes/index_reads
python3 -B "$d/score_reads.py" build-release/svlens
python3 -B "$d/score_reads.py" build-release/svlens --split
python3 -B "$d/score_reads.py" build-release/svlens --sweep "$d/sweep.csv"
```

`alerts` counts directed FF pairs with a violation or caution. `graph`
counts directed edges. `pins` checks presence at individual offsets.
`data` and `control` check roles against the same candidate population.
The five counts overlap. A missing path between known FFs can score as
a miss. Missing FFs, incomplete evidence and setup notices contribute to
`unsupported` and make the scorer exit with status 1. Those inputs receive
no credit as correct negatives. The packed sweep has no negative FF pairs,
so its alert false-positive rate is undefined. Use the scalar examples
for a mixture of active and absent FF pairs.

`review` counts designs where the two synthesis frontends agree or differ
and checks the [index arithmetic advisory](../../../../docs/schema/cdc_network.md#indexed-read-evidence)
independently. An older binary can lack this field. A review is a reason
to inspect the mapped D cone. It earns no credit for detecting missing
pins or warnings.
