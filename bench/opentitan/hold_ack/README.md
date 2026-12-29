# Flash RMA acknowledgement at the LC synchronizer

The Earlgrey acknowledgement changes from `Off = 0101` to `On = 1010`
after successful completion. Its four bits enter **one** two-FF
synchronizer. Two buffered copies share the second stage. Every lane
copies the sender on each receiving edge outside reset, including the
lanes whose asynchronous reset value is one.

## Local experiment

[ack.sv](ack.sv) starts at the final Flash entry with ACK Off and cuts
the preceding work at its completion and health inputs. A common reset
initializes this local interval. The actual chip has separate resets.
Completion and health are held fixed, with no reset after release.
A successful completion enters the response state on MAIN edge 1 and
sets ACK On on MAIN edge 2. The waiting control never completes.
The error control goes to the terminal invalid state. In both controls
the sender retains Off at every edge.

[expected.csv](expected.csv) fixes seven cases. The first three use
the original receiver reset value. Four variations change only the
receiver reset word to test direct-copy recognition. In [replay.sv](replay.sv)
Icarus checks all five cyclic rotations of four MAIN edges and one IO
edge per period. The clock periods of 1 and 4 ns are test inputs.
An ACK change since the preceding IO edge, or since release for the
first IO edge, counts as late. The checker follows each FF and both
outputs. The two stable controls check source retention. They provide
no successful transaction.

The optional CLI comparison expects a structural `Ac_cdc04` CAUTION
with a two-FF chain in every case. It explicitly selects the first
stage with `--data-hold-direct`. An active ACK must have a direct-copy
witness and VCD under both free and periodic clocks. A stable control
must have a reset invariant. A default report that classifies a direct
capture without a data-hold assessment is not a proof.

## Replay

From the repository root with Python 3 and Icarus Verilog on PATH, run

```sh
b=bench/opentitan/hold_ack
python3 -B "$b/check.py"
python3 -B "$b/check.py" --svlens build-release/svlens
```

For a differential check, prepare the [pinned checkout and generated
primitives](../README.md) and install Yosys with Slang. The comparison
uses only a local cut. It does not elaborate the SoC.

```sh
python3 -B "$b/check.py" --pinned --svlens build-release/svlens
```

[pinned.py](pinned.py) verifies [source hashes](sources.sha256), extracts
the terminal ACK decision and FF assignments and connects the original
`prim_lc_sync` instance and primitives. The first three cases compare
both implementations after reset and after every clock edge. Yosys
independently checks the three FF banks, clock and reset pins, D/Q lane
mapping and duplicated output wiring. The four receiver reset mutations
are tested only on the local model.

[skew.sv](skew.sv) separately applies one mixed input sample to the
original synchronizer, followed by two samples of On. All 16 choices
of old and new bits are exercised. Fourteen produce an intermediate
code on the second edge. Both copies always agree, and both reach On
on the third edge. These are digital test stimuli, not probabilities.
The tests do not establish whole-chip reachability, physical skew,
metastability or a downstream logic failure.

## RTL references

Paths are relative to lowRISC OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355` (Apache-2.0).

* `hw/ip/flash_ctrl/rtl/flash_ctrl_lcmgr.sv:123-133,289-290,392-423,668`
  registers the ACK, checks final completion and status, and drives the output.
* `hw/top_earlgrey/rtl/autogen/top_earlgrey.sv:1667-1684,2083-2095`
  connects Flash and LC across the MAIN and IO divide-by-four domains.
* `hw/ip/lc_ctrl/rtl/lc_ctrl_pkg.sv:34-40` defines the code words.
  `hw/ip/lc_ctrl/rtl/lc_ctrl_fsm.sv:104-111` sets the copy count to two.
* `hw/ip/prim/rtl/prim_lc_sync.sv:33-60` instantiates the two-stage
  primitive with reset Off and buffers its output for both consumers.
