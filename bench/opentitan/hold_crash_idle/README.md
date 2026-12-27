# CPU dump and wake recording in Earlgrey

Run from the repository root after preparing the pinned Earlgrey file list.
Yosys with the Slang plugin must be on PATH.

```sh
python3 -m unittest bench.opentitan.hold_crash_idle.test_crash_idle
python3 bench/opentitan/hold_crash_idle/crash_idle.py --output /tmp/hold-crash
```

The runner elaborates the RTL independently of svlens. It checks each FF's
asynchronous load, reset and clock, then exports the exact D cones with named
inputs. The optional `--net` accepts a trusted flattened Slang JSON from this
same checkout. `expected.csv` lists seven banks including the four 32-bit
slots. `prove.ys` checks one-step induction obligations with reset
inactive. The reset values in the CSV establish their bases.

## CPU dump

The four Ibex sources are MEPC, the I-cache output address, the ID-stage PC
and the last load/store address. The [lane map](lanes.csv) comes from
tracing each dump pin back through buffers to a positive-edge FF on the
Ibex core clock. `first` and `slot` are the starting RTL source bit and
flattened destination bit. Both increase by one for `width` positions.
The empty source denotes a constant zero. In particular the instruction
cache address is indexed [31:1] and slot bit 64 has no FF source.

With no CSR restrictions SAT checks the complete receiver equation
`slots_d = (en && dump_event) ? dump : slots`. All 128 dump inputs
are independent for this check, even the position tied low upstream.
Composing the equation with the lane map gives 127 sensitive FF pairs
and 16,129 insensitive pairs in the 127 by 128 data matrix. These are
single-edge dependencies at the cut. The controls stay fixed when a
source bit changes.

Pass `--report PATH` to compare an optional svlens CDC JSON against the
four independently extracted bank pairs in `coverage.csv`. Each row
counts structural matches and entries carrying a hold check. An absent
bank scores zero, and duplicate rows remain visible. These counts do
not evaluate bit coverage, hold safety or reachability.

```text
reset -name u_rstmgr_aon.local_rst_n -value 0 -async
set_case_analysis -name u_rstmgr_aon.u_reg.cpu_info_ctrl_en_we -value 0
```

After this local reset, keeping the decoded write signal low allows writes to
all other addresses. At each edge starting with CPU_INFO_CTRL.EN zero,
SAT proves that capture is off, every slot retains its prior value and

```
cpu_we = reg_we && !reg_error && reg_addr == 0x18
next_EN = cpu_we && cpu_regwen_qs && reg_wdata[0]
```

Keeping just the right side of the second equation false on every edge
also works. It permits a locked write and a write that updates only the
index. The scalar SGDC candidate above is more restrictive. The five
[edge cases](cpu.csv) all include a simultaneous dump event. Even then
an unlocked write of one arms the next event. The CSV gives decimal
inputs and expected results. Only inputs constrain the SAT witnesses.

The slots have a **different** reset, `u_rstmgr_aon.rst_ni`.
It must stay inactive for arbitrary prior data to survive. Starting the slots
at zero additionally requires that reset to have acted. The two local controls
show a write of 1 to offset 0x18 with the bank unlocked, followed by an event
capturing all 128 ones.

### I-cache next PC

The extractor follows all 31 I-cache `output_addr_q` D inputs, including
the enable mux and the local valid and increment logic. These are rising
edge FFs with **no reset**. Their initial address is arbitrary. The
pinned design ties branch mispredict low and delivers `{output_addr_q, 1'b0}`
to slot 2. The cut leaves branch, target, readiness, data-valid, output
data and error plus the skid buffer contents free.

[Three SAT obligations](nextpc.sv) check the complete update equation,
retention without branch or readiness, and a guaranteed change on
every accepted non-branch fetch. A branch redirects before the
increment. Otherwise an accepted fetch advances by two or four bytes
modulo 2³². The [six edge controls](nextpc.csv) include a stall, no
valid instruction, both increments, a redirect and a wrap. Addresses
and instruction words are decimal. No prerequisite fixes the old PC
in the universal checks.

### Write and capture across time

The [timing miter](timing.sv) feeds back the extracted EN and slot D
inputs to their own Q pins, starting at the verified reset values.
A free local data source starts at zero. Its 127 lanes can change on
a CPU tick, and the alignment bit stays zero. At a coincident edge
each lane can independently present the old or new value. The model
allows skew digitally and does not predict physical resolution.

The [five schedules](timing.csv) each generate a WaveJSON trace and
a VCD named after the case. `take_new` and `stored` are hexadecimal.
Use `sys_tick` and `cpu_tick` for the actual model events. The VCD
clock pin is a placeholder for the SAT step. The four pre-edge samples
cover the following sequence.

1. Write one to CPU_INFO_CTRL at offset 0x18.
2. The prior case changes all four local input words to 12.
3. Request a dump. All other cases change the words on this step.
4. Observe the stored words and the cleared EN bit.

With the write unlocked and the source already changed by step 2,
SAT proves capture agrees with the source for every input value.
For a locked bank SAT proves that EN and the slots remain zero
over four steps even with arbitrary tick and event sequences.
The coincident witnesses can store 0, 12 or a mix of 4 in every
word. These traces start at the local reset values. The source
transitions, write transaction and dump event are free stimuli.
The check does not establish that Ibex can produce those four words
together or that a system reset can coincide with that write history.

### I-cache to slot 2

The [composed miter](pc_capture.sv) connects the extracted I-cache FF
update to the [same receiver](timing.sv) at dump bits [95:64].
The first step redirects to 252 and writes CPU_INFO_CTRL.EN.
The receiver starts at its verified reset values. The source PC
can start at any address. Every [schedule](pc_capture.csv) has a
four-step SAT proof of the final PC and stored word for all such
starts. One example per schedule selects initial PC zero for VCD
and WaveJSON replay. Values are decimal except `take_new`, the
hexadecimal mask selecting new bits on step 3.

With a valid uncompressed word, no error, an empty skid buffer and
readiness, the next CPU tick advances 252 to 256. Capture at the
subsequent system tick stores 256. Coincident ticks can instead
store the old 252 or the new 256. Selecting only the new bit 8
produces 508, which is neither endpoint. The stall case keeps PC
and slot 2 at 252 after the capture. In the early case, an event
at the enable write leaves storage at zero and arms a future dump.

These examples constrain the local fetch, redirect, CSR and dump
event inputs. They verify the sender and receiver D cones under
these inputs. They do not establish a complete program, CSR bus
history, clock phase relationship or physical failure.

## Wake recording

The two Ibex paths from fetch enable and the synchronized enable enter via
the CPU sleep input to the power manager. This local SGDC candidate allows
writes to other registers from reset release.

```text
reset -name u_pwrmgr_aon.rst_ni -value 0 -async
set_case_analysis -name u_pwrmgr_aon.u_reg.control_low_power_hint_we -value 0
```

For any edge starting with CONTROL.LOW_POWER_HINT zero, SAT proves

```
hint_we = reg_we && !reg_error && reg_addr == 0x10
next_hint = hint_we && ctrl_cfg_regwen_qs && reg_wdata[0]
```

Only the second expression needs to stay false. Even a CONTROL write
that sets bit 4 and clears bit 0 is compatible. With hint zero the decoded
`u_pwrmgr_aon.low_power_hint` and the low-power entry input are zero.
The fall-through input is then true exactly in FastPwrStateFallThrough,
independent of CPU sleep. Other wake sources remain free.

Keeping all seven info bits zero requires a separate argument. Starting
with record_en and info zero, SAT proves info stays zero for any W1C
traffic and the next record_en is
`low_power_q && !start_capture_q1 && !record_dis_i`. The delayed sample
always takes low_power_q. Suppressing recording only on rising edges is
therefore sufficient, even if power repeatedly changes. Both low_power_q
and its delayed sample reset to 1. A later low level alone says nothing
about previous rising edges.

The [six cases](wake.csv) exercise writes and re-entry at the local cut.
The `wake_clock` and `wake_arm` inputs differ only in the specified
recording disable bit. Only the latter arms recording. The two decoded
write candidates in this document apply to the named cones. Other paths
using the same CSR buses need separate checks.

The four wake controls cover a write to offset 0x10, re-entry arming recording,
and two FallThrough edges with a previously enabled hint and recording. Holding
the other relevant inputs fixed, changing CPU sleep changes bit 5 of info.
These are local edge witnesses. Their complete system histories, asynchronous
timing and reachability through the bus or FSM are outside this check.
