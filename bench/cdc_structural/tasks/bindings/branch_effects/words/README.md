# Task branches writing two words

Sixteen circuits check whether a task can modify two receiving words
without losing or inventing CDC paths. Launch FFs p, t, u use src_clk.
Capture FFs q and snapshot use dst_clk. The CSV covers all six pairs in
each circuit, with 67 raw crossings and 29 absent pairs. Only these
five architectural FFs count. Temporary words and copies of arguments
do not add scored endpoints.

## Reference behavior

The shared task starts with a and b cleared. When p is one, it writes t
to a[1]. Otherwise it writes u to b[0]. On the same edge q takes a[1]
and snapshot takes b[0]. With binary inputs, p selects both paths, t
can change q alone, and u can change snapshot alone.

The following sites retain these binary values.

* full writes whole scalars, same writes two lanes of one word, and
  double explicitly clears the opposite word in each branch.
* inline omits the task. nba writes both capture FFs directly.
* local and input update task locals or input copies before scheduling
  the captures. output and output_seed initialize output copies inside
  the task. Only output_seed also initializes the caller's words.
  inout copies the caller's initial words into the task.
* case has a default. binary has only the labels 0 and 1. On X or Z,
  binary leaves both words at zero while case takes the default.
* old_guard starts a[1] at p and tests this bit before changing it.
  The previous p feeds both a data and a select pin on the path to q.
  Both Yosys frontends preserve these paths after process lowering.
  The CSV marks this pair once as both. An unknown p reaches q unchanged.

Two sites have additional binary paths. In old_rhs the initial a[1] is u.
The false branch copies it to b[0], so u can also change q. In double_copy
the true branch assigns t to a[1] before inverting that bit into b[0].
The false branch copies u into both. Both data sources now reach both
destinations. Inverting only on the true branch keeps the two destinations
distinct after synthesis.

## Independent checks

Run here with Python 3.10 or newer, Icarus and Yosys with Slang.

```sh
python3 -B test_words.py
python3 -B check_labels.py --save out
cd out/words_shared
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys native.ys
yosys -m slang slang.ys
```

The checker compares 1,024 four-state RTL captures to the predicates,
including 704 direct comparisons with inline assignments. Binary
single-input changes decide which sources can affect a captured value.
Roles come from the circuit after Yosys proc and before synth. The
checker follows each D pin back to launch FFs and preserves mux lanes
and select roles. It checks 35 data pairs, 31 control pairs, one pair
with both roles and 29 absent pairs.

Native Yosys proves eight binary captures per circuit. Slang proves the
same eight on 15 circuits. The installed Slang frontend rejects task
inout arguments, so only the native reader checks that circuit. Across
both readers this gives 248 SAT checks and 496 binary netlist replays
after proc and synth. X/Z differences in the netlists are reported
separately. The unit tests use two unscored edits to confirm that
reevaluating the guard or reversing the write order changes the result
in Icarus and both SAT runs.
