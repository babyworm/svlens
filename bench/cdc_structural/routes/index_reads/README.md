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
