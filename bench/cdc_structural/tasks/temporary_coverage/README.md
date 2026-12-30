# Which blocking assignments require stored state?

These 12 circuits launch p, t and u on src_clk and capture q and
snapshot on dst_clk. The caller exchanges packed words a and b through
either a concatenation or an automatic task. Every circuit has five
visible FFs. The CSV scores 24 additional candidate words. A blank
held_bit means that no previous value of that word is required.

## Final input pins

For the six circuits that retain a bit, the checker also reads the
pins on the packed word `a` after `proc` and `opt`. In order from the
least significant bit, the sources are `u, p` at width two and
`u, t, p` at width three. Reversing the declaration changes indices,
while these offsets stay the same. The final exchange copies all of
`b` into `a`. Earlier writes can still reach `snapshot` through the
exchange. They do not add D inputs to the stored word. Count these
14 pins separately from the six bits needed after `synth`.

## State equations

On every destination edge q captures u. After the exchange the high bit
of a takes p. Call its value before the edge old_p. Only six circuits
need this bit across destination edges. No circuit needs the old b.

* whole and split fill both words with complete assignments or disjoint
  bit stores. overlap and reverse also cover every bit, using intersecting
  slices in descending and ascending ranges. Snapshot captures t.
* guard writes a[1] only if p is one. Snapshot captures t in that case
  and old_p otherwise.
* early schedules the snapshot read before a[1] is overwritten. Even
  though every lane is written later, snapshot captures old_p.
* The two hole cases write the middle bit twice and leave the high bit
  untouched before the exchange. Snapshot captures old_p. The retained
  bit is a[2] for [2:0] and a[0] for [0:2].

## Independent checks

Run here with Python 3.10 or newer, Icarus and Yosys with Slang.

```sh
python3 -B test_coverage.py
python3 -B check_labels.py --save out
cd out/guard_task
iverilog -g2012 -s tb -o sim top.sv rtl_tb.sv
vvp sim
yosys native.ys
yosys -m slang slang.ys
```

The testbench first captures zero, then a chosen old_p with t and u
zero. After loading the current p, t and u it checks that all five
visible FFs match across histories. It then takes exactly one destination
edge. Two different results from those same visible FFs establish that
at least one additional bit is necessary. Of 96 binary comparisons with
old_p flipped, 40 differ. The full test includes 3,072 four-state RTL
captures.

SAT after proc checks that the equations suffice for arbitrary prior
state. The complete cases leave both words free. The others enumerate
every prior a and leave b free. The proof checks both outputs and the
next a on each step. Each frontend runs 304 proofs and replays 192
binary histories after synthesis.

## Interpreting inventory.json

The inventory records distinct FF output bits after proc, opt and synth
for each reader. A temporary may have a generated FF after proc. In the
tested Yosys build, opt leaves the five visible FFs plus all two or three
bits of a in cases with history. After synth only the required high bit
remains in those six circuits. The checker verifies final counts and
names separately from the RTL history test. Tool versions can change
intermediate counts. The CSV denominator counts candidate words. Generated
cells and CDC warnings are separate measurements.
