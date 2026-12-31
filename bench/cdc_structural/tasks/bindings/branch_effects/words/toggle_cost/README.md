# Repeated bit writes before task return

An automatic task in the [two-word receiver](../README.md) inverts one
bit repeatedly with blocking assignments. The final branch writes
`a[1] = t` when `p` is high and otherwise writes the second captured
lane from `u`. All writes finish on one destination edge. The repeat
count measures statements within a call, with no extra clock cycles.

The [23 circuits](designs.py) span eight forms. The [labels](labels.csv)
cover every pair of three launch FFs and two receiving FFs. They identify
46 control paths, 49 data paths and 43 absent pairs. Only p, t, u, q and
snapshot are scored. A task expansion limit leaves its paths unverified.

## Expected observations

When p is one, q takes t and snapshot takes zero. Otherwise snapshot takes
u. The forms differ in what reaches q when p is zero.

* `shared` starts a and b at zero. Each inversion toggles `a[1]`, so q
  takes the low bit of the count. Counts 0, 5, 6, 9, 10 and 15 include
  the original circuit and bracket two observed expansion limits.
* `same` uses `a[0]` for snapshot. `copyout` initializes two output
  arguments inside the task and copies both words back at return.
  Both forms have the same captures as `shared`.
* `live` seeds `a[1]` from u. For binary inputs, q takes u after an even
  count and its inverse after an odd count. This is the only form where
  u can affect both outputs.
* `neighbor` seeds and toggles `a[0]`, leaving `a[1]` zero.
  `shadow` toggles a live `a[1]` and then clears it before the branch.
  In both controls u can reach snapshot alone.
* `pair` writes `{1'b0, y}` to both lanes of a before the toggles.
  `local` does the same in a task variable and copies its upper bit to
  `a[1]`. Reading that bit back selects a two-state literal from a
  four-state word. Both forms have the same captures as `shared`.

All forms include counts 10 and 15. `pair` and `local` add count 1. A zero-count `live` control exposes
the four-state difference between a copy and two inversions. Inverting
Z produces X and another inversion leaves it X. Unknown p takes the
procedural false branch.

## Reproduce

Use Python 3.10+, Icarus and Yosys with Slang. Run from the repository root.

```sh
b=bench/cdc_structural/tasks/bindings/branch_effects/words/toggle_cost
python3 -B "$b/test_toggle_cost.py"
python3 -B "$b/check_labels.py" --save build/toggle-cost
```

The [shared checker](../../check_labels.py) runs 1,472 RTL vectors over
all four-state launch combinations. For binary vectors it checks that
changing one input can affect exactly the labeled outputs. Native Yosys
and Slang independently check FF clocks and data and selector roles,
prove 368 binary transitions with SAT and replay 736 binary vectors after
process lowering and synthesis. The checks call no CDC tool.

Icarus 12 and 14 agreed on the RTL. X/Z netlist results are counted
separately. For example, `toggle_shared_0` with `{p,t,u}=X10` produced
`{q,snapshot}=00` in RTL and X0 after process lowering. The structural
labels make no claim about physical timing or synthesized X/Z behavior.
