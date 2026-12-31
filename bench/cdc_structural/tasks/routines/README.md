# Register writes in every kind of routine

A void function and a static task write registers just as an automatic
task does. Each of the fifteen bodies in [designs.py](designs.py) appears
in four forms: automatic and static, as a task and as a void function.
The launch FFs of `q` and `r` are the same in all four.

Six more circuits read a local, an output or a function result before
writing it. In a static routine that value is what the previous call
left, so `p` or `t` reaches the register one call later. svlens does not
model this hidden register. It must give a `local_value` notice and must
not report a pair outside the labels. `held_initial` writes only an
output argument. There svlens reports every input of the call instead,
which includes a false `t` to `q` pair.

`ROLES` holds blocks whose finding depends on more than the pairs, such
as a reset, a divider or a third stage. A routine that holds the whole
body of a role must get the same findings as the body in the block.
`SHIFT_ARGUMENTS` does the same for a shift register that is an argument
of its own routine, also with a tap on an early stage.

`SECOND_WRITERS` adds another block that writes the register of a divider
or the latch of a clock gate. The clock is then no longer divided or
gated, so the crossing must get a violation. `SINGLE_WRITERS` has other
blocks that only write other bits, or that are in a generate branch that
is not there. `SHARED_BITS` has writers that do reach the bit, for example
through an index, a `ref` port or a task that svlens cannot expand.

`OUTSIDE_TAPS` calls a function from another module to read the first
stage of a synchronizer. `OUTSIDE_SHIFTS` does so with the routine that
shifts the register, or through its static local or argument. If three stages
are required, the violation must stay.

`WRITING_PLACES` uses the value of a function that also writes a register
in conditions, loop bounds, indices and other places outside a call
statement. svlens does not follow that write and must give a notice.
`LOST_OUTSIDE` does the same for routines of a package or an interface and
for static locals. `NOTHING_LOST` must not get a notice.

`ARGUMENTS` passes a function that keeps static state and cannot be
expanded as the only argument. The functions in `WRITING_ARGUMENTS` also write a
register. svlens must give a notice for that lost write.

The [test](test_routines.py) builds the labeled circuits (the fifteen
bodies and the six with kept values) in Verilator, changes
one launch FF at a time and requires exactly the labeled registers to
change. It calls no CDC tool. Icarus is not used, because it rejects a
nonblocking assignment in a function.

```sh
python3 -B bench/cdc_structural/tasks/routines/test_routines.py
```
