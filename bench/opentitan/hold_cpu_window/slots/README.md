# CPU dump words before and after SYS reset

An IO/4 sample can store all four pre-reset CPU words. SYS then clears
the live MEPC and last address. The two PC flops retain their values
until another enabled update. The receiver uses its own external reset.

These are conditional digital observations. None of the four
[data-hold paths](../../hold_crash_idle/lanes.csv) receives a whole-chip
safety or violation label here.

## Reproduce

Prepare the [pinned checkout and generated primitives](../../README.md#manual-steps)
at OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Use Python
3.10+, Yosys with Slang, Verilator 5 with timing support, Make and a
C++20 compiler. Run from the repository root.

```sh
b=bench/opentitan/hold_cpu_window/slots
python3 -B "$b/slots.py" --output build/cpu-slots
python3 -B -m unittest discover -s "$b" -v
```

Set `CPU_SLOTS_RTL=1` to include the full replay in the unit tests.
The runner checks [additional RTL hashes](sources.sha256) alongside
the [controller hashes](../../hold_cpu_reset/sources.sha256). A matched
run produces `results.csv`, per-run logs and VCDs, plus three Yosys SAT
control traces. The published [labels](expected.csv) apply to the
specified inputs only.

## What to inspect

The four hex words run left to right from slot 3 to slot 0.
`old` precedes the last gated CPU edge. `pins` is the actual
`crash_dump_o` just before IO/4 sample 35. `after` shows those pins
after the edge settles with MAIN stopped. `stored` concatenates four
slot reads, also checked against `slots_q`. The four `updates` bits
are the source enables on that last CPU edge.

* `load` updates slot 1 from 0x119 to 0x11d. The byte address includes
  the low bits dropped from the word-aligned bus address 0x11c.
* `csr` updates slot 0 from 0x118 to 0x11c. A write of 0x11d to MEPC
  clears bit 0.
* `pc` and `jump` both advance slot 3 from 0x80f8 to 0x80fc. The jump
  redirects slot 2 to 0x8108 and clears `instr_valid_id_o` at the
  sample. The stored ID address alone cannot establish retirement.
* `unarmed` has the same load and reset, with capture disabled. `quiet`
  arms the receiver and omits the reset request. Both leave slots zero.

## Boundary of the experiment

[The bench](slots.sv) runs the pinned `ibex_top` using Earlgrey's
processor parameters through `SecureIbex`, boot base 0x8000 and inactive
interrupt and debug inputs. It uses the MAIN gate, CPU gate, two fetch
synchronizers and SYS reset leaf. The four original source FFs must
match the dump pins. The instruction and data buses use synthetic
one-cycle responses, no errors and zero read data. The program executes
ADDI, CSRW and LBU with 0, 1 or 2 leading NOPs. The jump case inserts
JAL at 0x80f8. No ROM image or bus fabric is exercised.

The [terminal cut](../terminal/) supplies the power FSM, status filter,
reset controls, EN register and dump slots. The controller and slot
resets release after sample 1, with power-up requested at sample 2.
Scan is off, CPU permission is On, completion inputs are high and other
root enables follow the IP request. There are three noncoincident raw
MAIN rises per IO/4 interval. This is an event order with no timing
margins. Verilator uses `--x-initial-edge` for resets already low at
startup and random initialization seeds 1, 3 and 17.

The EN write at sample 30 and NDM pulse at 33 are driven boundary
inputs. Yosys independently checks the 35-step control history and
post-edge SYS and EN states for each input pair. SAT does not verify
the program or generate the CPU words. The [cold control proof](../../hold_cpu_controls/)
can exclude the request, and [the no-write window](../../cdc_audit/top-earlgrey-window.sgdc)
disables EN writes. A reachable whole-chip request, firmware transaction,
physical timing and a data-hold obligation spanning reset remain open.
