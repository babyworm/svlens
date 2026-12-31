# Earlgrey power manager configuration hold

Twelve configuration bits share a slow-domain load pulse. In the reduced
interface a write during synchronization can change any of the twelve bits
between the previous slow edge and the capture. If writes stop until the
return pulse clears the busy register, all twelve hold under the model below.

## Reproduce

Use the pinned OpenTitan checkout from [the benchmark](../README.md) and run
these commands at the repository root. Python 3.10+, Yosys with yosys-abc
and Verilator with timing support are used for the full experiment. Extraction
and the optional svlens regression use only the Python standard library.

```sh
case_dir=bench/opentitan/hold_cases
out=build/earlgrey-hold-cases
python3 "$case_dir/extract.py" "$out"
python3 "$case_dir/formal.py" "$out/pdr"
python3 "$case_dir/replay.py" "$out"
SVLENS=build/svlens python3 "$case_dir/test_pwrmgr.py"
```

The extractor checks [source hashes](sources.sha256), follows all seven
conditional assignments under `slow_cdc_sync` back to the register instances,
and writes `pairs.csv` with full-chip endpoints and bit indices. Selection uses
no svlens report. Both generated designs have top `dut`, clocks `clk_i` and
`clk_slow_i`, and a common active-low `rst_ni`. Retain the generated LICENSE
with those designs. The upstream files are from lowRISC OpenTitan commit
`ed044fc9760bdf9fc075d0015ba1db07fa075355`, Apache-2.0.

## Scope of the labels

[expected.csv](expected.csv) records results per source FF and receiving bit.
The 12 source FFs feed 7 destination registers. These related observations
cover a single protocol. The reduced designs retain the actual subregister
cells, generic synchronizer cells, forward and return pulse synchronizers,
and slow capture block. See `hw/ip/pwrmgr/rtl/pwrmgr_cdc.sv` lines 96–103,
152–170 and 206–213, `pwrmgr.sv` lines 206–214 and 242, and the generated
`hw/top_earlgrey/ip/pwrmgr/rtl/autogen/pwrmgr_reg_top.sv`.

The interface cuts the bus after write authorization. `write_slot` selects
one accepted register group per fast edge using its decoder index. Slots
4, 7 and 10 update the control, wakeup and reset fields from `reg_wdata`.
Slot 5 with bit 0 high requests synchronization when idle. Other commands,
including repeats while busy, have no effect on the request. The open
environment allows configuration writes while busy. The locked control
suppresses them until the acknowledgement. This is an explicit environment
restriction. The example declaration `DECL-PWRMGR-REG` assumes stable
configuration. Neither that declaration nor a successful proof under the
lock establishes that all accepted SoC transactions enforce it.

ABC PDR considers arbitrary sequences of single fast or slow edges after a
joint reset. Each formal frame updates only the selected domain. The monitor
records the source value at every slow edge. Capture requires a previous slow
edge and a high pre-edge load pulse.

* `open` requires a witness in which the new value differs from both the
  previous source sample and the old destination. For example, request a
  sync, advance the toggle on the next fast edge, tick the slow clock twice,
  write wakeup bit zero to one, then tick the slow clock again.
* `locked` requires an unbounded proof that the source value at capture
  always equals its previous slow sample, even if the destination would
  keep its value.
* `cover` requires a witness of a changed destination under the lock so a
  permanently disabled receiver cannot pass silently.

Verilator replays all 24 witnesses on the generated two-clock designs by
driving only reset, clocks and writes. The test checks the load pulse and
the values on both sides of each final capture. ABC timeouts or missing
witnesses fail the experiment. The labels exclude simultaneous clock edges,
physical timing, metastability, independent reset sequences and the legality
of a write stream under any particular firmware or bus implementation.
They cannot certify the corresponding full-chip transfers.

## Check the original register bus

After preparing the Earlgrey filelist, run the following commands from
the repository root with Yosys and the Slang plugin on PATH.

```sh
python3 -B bench/opentitan/hold_cases/bus.py build/earlgrey-pwr-bus
python3 -B bench/opentitan/hold_cases/test_bus.py
```

[bus.sv](bus.sv) instantiates the original pwrmgr IP and its TL-UL
integrity generator. Both domains reset together. Other peripheral
responses are held at zero. The monitor requires three accepted
PutFullData writes and three AccessAck responses without errors. It
also checks the busy bit on the late write, the load pulse, and both
the old and new data on each side.

The first write sets CONTROL to 0x80 so the sender matches the receiver
reset state. A sync request is accepted at step 11. The three slow edges
are at steps 15, 17 and 23. For each of WAKEUP_EN, RESET_EN and CONTROL,
write the changed field group at step 7 or step 19. The former schedule
holds at capture. The latter changes every selected bit between the last
two slow edges. Both schedules must cause an actual change at the receiver.
Changing a write address to a read-only register must invalidate the check.

The six bounded SAT results in bus.log support 12 FF-pair observations
in bus.csv. These are IP-level schedules with independent edge ordering.
The harness leaves the original register permissions and busy logic in
place. It does not establish reachability through the SoC interconnect,
firmware, boot sequence or a particular clock ratio.
