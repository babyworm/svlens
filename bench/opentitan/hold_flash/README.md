# Timer input and the flash program register

Both 64-bit mask_q registers are insensitive to changes of the timer
interrupt at a single receiving edge, given common pre-edge register
values. Earlier changes can affect those values. This experiment does
not establish a multicycle hold or a physical timing property.

Prepare the [pinned Earlgrey checkout and filelist](../README.md) at
ed044fc9760bdf9fc075d0015ba1db07fa075355. Run from the repository
root with Yosys and Slang on PATH (tested with Yosys 0.72+34).

```sh
python3 -B bench/opentitan/hold_flash/flash.py build/earlgrey-flash
python3 -B bench/opentitan/hold_flash/test_flash.py
```

## Extract the endpoints

The script checks [reviewed sources](sources.sha256), elaborates the
whole SoC and finds the timer interrupt FF and every program mask FF
in the flash banks. It restores the generate scope from prim_intr_hw.sv
lines 39–47 to use the RTL hierarchy. No detector report enters the
extraction. This is a targeted sample of two pairs.

At each bank, trace backwards from the live data input to require a
structural timer candidate. This conservative check need not sensitize
the upstream path. Cut the live word and the counter advance request.
Keep the actual logic driving mask_q and the one-bit phase counter cnt.
Every other FF output is a shared arbitrary pre-edge value. The timer
must be absent from this remaining cone and from the receiver clock
and asynchronous load cones, including latch inputs. Check the reset
values, polarities and common clock and reset nets of cnt and mask_q.
Distinct timer and receiver clock nets do not establish clock periods
or asynchronous timing.

## Compare both phases

[The miter](miter.sv) compares two copies of each extracted bank. Both
live words and advance requests vary independently, covering arbitrary
effects of the timer at these cuts. Check both values of cnt separately
so synthesis can drop the unused data cone before SAT solving.

* At cnt=0 the receiver D equals its previous Q even if live data changes.
* At cnt=1 a write uses a completed word independent of current live
  data. The counter can advance differently after the edge.

The SAT query also compares the D inputs and phase updates with the
[reduced transfer](phase.sv). The receiver load condition comes from
flash_phy_prog.sv lines 220–230. The counter and ready signal come
from prim_gf_mult.sv lines 83–130. The fixture uses arbitrary live words
for the two source values and a shared completed result at cnt=1.

The script requires both phase difference queries to be unsatisfiable.
It also requires two witnesses per bank. At cnt=0 the EARLY=1 control
bypasses the ready condition in the reduced RTL, allowing all 64 bits
to differ. At cnt=1 the actual bank must admit a load changing all
64 bits relative to the previous word. These witnesses concern free
pre-edge states. Reachability from reset and changes caused by
asynchronous reset between observations are outside the experiment.

See labels.csv, bank*_phase*.log and the WaveJSON models in the output
directory. The generated full-chip netlist is local evidence.

## Read FIFO storage

The same phase decision gates two further 128-bit receiver groups in
flash_phy_rd.sv lines 465–496. Run the checks separately to preserve
both sets of labels.

```sh
python3 -B bench/opentitan/hold_flash/flash.py --fifo build/earlgrey-flash-fifo
python3 -B bench/opentitan/hold_flash/test_fifo.py
```

For each bank the extractor checks the two unreset 64-bit DFFs that
drive storage at prim_fifo_sync.sv lines 141–147. It verifies their
clock and checks the write pointer and request against the local
counter clock and reset. Each storage bit starts at an arbitrary value
shared between the two observations. No assumption that reset clears
the FIFO words enters the proof.

[The FIFO miter](fifo_miter.sv) compares both words together against
the original bank and the [reduced receiver](fifo.sv). The two phases
again exclude a single-edge dependence. For each word independently,
the early control must allow all 64 bits of that word to differ while
the other word agrees. In the active phase there must also be a real
load changing all bits of just that word. The full FIFO pointer logic
remains in the bank. These checks do not establish that any of the
selected pointer states or input sequences occur during normal use.

## RMA word counter

The 10-bit `word_cnt` register in `flash_ctrl_lcmgr.sv` lines 484–492
is also insensitive to single-edge changes of the timer interrupt, given
common pre-edge register values and a common concrete choice for RTL
don't-care (`x`) literals across the two observations.

```sh
python3 -B bench/opentitan/hold_flash/word_count.py build/earlgrey-flash-word-count
python3 -B bench/opentitan/hold_flash/test_word_count.py
```

The extractor binds `word_cnt`, `rma_state_q`, and `beat_cnt`, checks
their shared clock and asynchronous load nets, verifies timer absence
from the clock, asynchronous load, and remaining combinational cones,
and requires a structural timer candidate at both banks' `host_req_i`
inputs. Every `'x'` input inside the extracted combinational cone is
converted into a shared free input bit so both copies of the extracted
logic evaluate the same concrete synthesis choice rather than two
independent netlists.

[The word-counter miter](word_count_miter.sv) proves `da == db` for all
shared pre-edge states and independent `host_a`/`host_b` values while
requiring three witnesses: `advance` (`word_cnt` increments by 2),
`clear` (`word_cnt` clears from a nonzero value), and `bypass` (the
`host_req_i` cut changes `done_i` at the same edge). Reachability from
reset and asynchronous reset changes between observations are outside
the experiment.

## Read, erase, program-error, and LCMGR control guards

Seventeen further resettable `u_flash_ctrl` registers are insensitive to
single-edge changes of the timer interrupt through both banks'
`host_req_i` inputs, given common pre-edge register values and common
RTL don't-care (`x`) resolution.

```sh
python3 -B bench/opentitan/hold_flash/ctrl_guard.py build/earlgrey-flash-ctrl-guard
python3 -B bench/opentitan/hold_flash/test_ctrl_guard.py
```

Thirteen of the seventeen destinations receive host paths exclusively
through four single-bit guards: `u_flash_mp.rd_done_i`,
`u_flash_mp.erase_done_i`, `u_flash_ctrl_prog.st_nxt`, and
`u_flash_ctrl_prog.op_err_o`. In `flash_phy_core.sv`, `host_req_masked`
only affects `ctrl_rsp_vld` on the `StIdle && !rd_i && prog_i` path,
which is mutually exclusive with `rd_done_o = ctrl_rsp_vld & rd_i` and
`erase_done_o = ctrl_rsp_vld & (pg_erase_i | bk_erase_i)`. In
`flash_ctrl_prog.sv` and `flash_mp.sv`, `st_nxt` and `op_err_o` only
depend on `flash_done_i` when `txn_err` is high, which simultaneously
forces `prog_done_o = prog_done_i | txn_err` to `1`. The remaining four
`u_flash_hw_if` targets (`addr_cnt_q`, `seed_cnt_q`, `validate_q`,
`err_sts`) are verified directly in the same miter.

[ctrl_miter.sv](ctrl_miter.sv) proves `diff_any_blocked == 0` across all
eight outputs simultaneously while requiring two open positive controls:
`diff_ctrl_rsp == 1` (`open_ctrl_rsp.json`) and `diff_prog_done == 1`
(`open_prog_done.json`).
