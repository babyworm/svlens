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

## Compare the detector and the independent proof

```sh
python3 -B bench/opentitan/hold_cause/test_svlens.py build/svlens
```

The original slow FSM consumes wakeup and reset requests masked by
configuration data from another domain. The local proof above assumes
digital sampling. The detector also checks the crossings that supply
the masks. A failed dependency keeps the original result unproven.

The independent-trigger control changes only the two slow FSM inputs to
use the requests before masking. Both request and acknowledgement loops
stay intact. The detector must prove stability there. The test repeats the
two ABC proofs and their changed-capture and bypass controls on this variant.
Bypassing the synchronized toggle on either version must prevent a proof.
All four configurations must keep the 12 separate configuration-write
counterexamples. These controls do not change the original SoC.

On the original IP, the cause check stays open. The dependency search
isolates the write from `u_wakeup_en_en_0.q[0]` to `slow_wakeup_en_o[0]`.
The regression joins the reported registers to their own violation and
trace. The cause check itself has no counterexample.

The SGDC control fixes the five wakeup and two reset masks as
`quasi_static` during transfers. The conditional proof of the cause
transfer must identify all seven assumptions. Each mask keeps its own
counterexample and its declaration. These assumptions apply only to
this comparison.
