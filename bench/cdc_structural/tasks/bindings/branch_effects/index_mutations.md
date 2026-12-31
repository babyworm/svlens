# Which selector errors preserve the FF pairs?

These 11 edits exercise ten existing local and constant selector fixtures.
They contribute no new designs, labels or score denominators. They test
whether a wrong address can escape detection when only FF pairs are compared.

Run from this directory with Icarus and Yosys with Slang. The last command
also runs an optional svlens comparison. The unit tests use Python alone.

```sh
python3 -B test_index_mutations.py
python3 -B check_index_mutations.py --save out
python3 -B check_index_mutations.py --svlens /path/to/svlens
```

For each edit, Icarus simulates the original and mutant for all 64 binary
values of (p, d, t, u, a1, a0). The checker validates original values and
dependencies, then finds the first change in (q, snapshot). For that same
input each Yosys frontend proves the original value, finds a counterexample
to that value on the mutant and proves the new value. A tool failure,
incomplete log or unchanged capture fails the run. The output directory
keeps both RTL files, the stimuli, captures, SAT scripts and logs.

Single-input flips give the FF pairs in each truth table. The only edit
in unchanged_pairs is wrong_direct_order. Swapping {a1, a0} to {a0, a1}
at lane 1 changes the output for 000101 from 10 to 11. Both versions
still use both address bits as controls.

With --svlens, original_mismatch lists checks whose original graph differs
from its labels. mutant_matches_original lists edited graphs with the same
FF pairs and roles as the original labels. This optional section does not
affect the independent witnesses. It compares endpoint roles only and
cannot certify signal ordering or functional equivalence.
