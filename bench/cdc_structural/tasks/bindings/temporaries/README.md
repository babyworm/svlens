# Which task variables need their own state?

The unit here is one named module variable in one circuit. The question
is whether its previous value must be retained as a separate endpoint
in the RTL analysis. A scratch variable can still carry data to a real
crossing at `q` or `snapshot`. Its path to that receiver must survive.

## Replay

Run from the repository root with Python 3.10+, Icarus Verilog and Yosys.
The checks are independent of svlens.

```sh
python3 -B bench/cdc_structural/tasks/bindings/temporaries/check_labels.py
```

[samples.py](samples.py) reuses all 16 deterministic [ordered task
designs](../effects/README.md), their seven controls and their original
receiver expressions. It adds seven examples that need previous state
and two unused writes. The order-dependent probes from the sibling
fixture are outside this set.

[check_labels.py](check_labels.py) exports two iterators.

* `cases()` yields `(name, rtl, scratch, retained)`. The two sets contain
  unqualified names. The first 23 rows reuse existing RTL and the next
  seven protect real state. Two originals with no intermediate writes
  have empty sets. [labels.csv](labels.csv) contains **40 scratch and
  seven retained variables**. Only those 47 entries are scored.
* `ambiguous()` yields `(name, rtl, unscored)`. Five entries belong to
  existing designs. Two use standalone blocking and nonblocking writes.
  [observations.csv](observations.csv) explains why no intent is assigned.
  A caller can ignore a function result even when it needs the side effect.

## Evidence

For each circuit the checker first inventories the destination FFs after
Yosys `proc`. It checks the launch wiring and clocks, then follows receiver
D inputs back through combinational gates to the Q outputs that feed
them. A blocking variable may have a D and Q in this netlist even if no
receiver needs its previous Q. After `opt`, the checker distinguishes an
alias of an output Q from an independent register.

The Icarus testbench replays all 16 sequences of two binary launch pairs.
Before the first edge it sets each candidate variable to every joint
binary seed, plus all X and all Z, and checks the value after release.
It checks the outputs on both destination edges. The independent
observer, when present, also samples before the first edge and after
each update. No two clock edges coincide. After optimization only the
retained variables need initialization.

* **Scratch** requires a same-edge use. For each launch pair a separate
  RTL experiment forces the variable to 0 and then to 1 in independent
  trials. At least one trial must change a receiver. Changing just the
  initial value before release must leave the observed samples unchanged.
* **Retained** requires an initial-state witness and a prior-Q path.
  `read_prior`, `prior_via_proxy` and `snapshot_prior` read the old value
  directly, through functions or via a blocking copy. `scheduled_prior`
  schedules a nonblocking update before the read. `conditional` can skip
  its write. `observer_wire` and `observer_proxy` expose the value to a
  third clock directly or through a function.
* **Unscored** covers unused destinations without a same-edge witness.
  The experiments cannot decide whether the designer intended storage.
  A missing witness alone cannot justify suppressing a warning.

## Reference run

Icarus 12.0 and Yosys 0.72+34 (`f91aacab1`) passed 2,976 two-edge RTL
sequences, 2,976 after `proc` and 848 after `proc; opt`. The separate
clamp experiments used 376 captures. Of the 40 scratch variables, 35
shared an output Q after optimization. In `conditional`, the **retained**
`saved` also shared the Q of `q`. Comparing names alone would miss that
distinction. These labels cover the sampled behavior of these circuits.
They do not establish a physical timing violation or a waiver.
