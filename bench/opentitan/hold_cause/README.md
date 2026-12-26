# Power-up cause sampling

Both bits of i_slow_fsm.cause_q stay unchanged from the previous fast
edge through the edge when i_cdc.pwrup_cause_o loads. This is one FF pair in the pwrmgr IP,
with a shared initial reset and ideal digital sampling.

Run from the repository root after preparing the [pinned checkout and
filelist](../README.md) for ed044fc9760bdf9fc075d0015ba1db07fa075355.
Use Yosys with Slang and yosys-abc on PATH (tested with Yosys 0.72+34).

```sh
python3 -B bench/opentitan/hold_cause/prove_cause.py build/cause
python3 -B bench/opentitan/hold_cause/test_cause.py
```

The script checks [reviewed sources](sources.sha256) and elaborates
pwrmgr including the two FSMs and synchronizers. All 227 FF bits start
at their RTL asynchronous reset values. Both resets then stay inactive.
At each formal step, either clock, both, or neither may tick. Concurrent
edges read the same pre-edge state. Other IP inputs vary freely. The
monitor samples cause_q on every fast tick. Unknown RTL constants become
free inputs before simplification.

ABC PDR checks each bit without a depth bound. The load requires a
previous fast sample and no change, including changes on a coincident
slow edge. [The monitor](window.sv) remembers intermediate transitions
even if a pulse returns to the sampled value. A separate witness requires capture to
change the destination bit. Replacing the synchronized toggle at the XOR
with the source toggle must permit a changed capture differing from the
previous fast sample. The script publishes labels.csv only after all six
checks pass. See generated monitor RTL, AIGs, PDR logs and ABC witnesses.

The proof excludes independent reset sequences, metastability and
physical timing. Witnesses use unconstrained IP inputs and do not establish
legal SoC transactions. The mutation is a control, separate from original RTL.
