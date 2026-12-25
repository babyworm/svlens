# Payload hold check, 2026-12-23

svlens passed a handshake whose data can change before the acknowledge.
checkrtl and rtl-buddy-cdc reported it
([comparison of 2026-12-22](open-cdc-2026-12-22.md)). svlens now
[searches both clock domains](../schema/cdc_report.md#payload-hold) for such a
change and prints the clock edges that lead to it. The numbers below compare
c452e28, the commit before the check, with the check.

All runs were local. The generators, the external inputs and the raw reports
are in the local review packet. The check and the generators were developed
together, so these results cannot rank the tools. No commercial tool was run.

## The reported handshake

| svlens | Finding | Exit status | With `--strict` |
|---|---|---:|---:|
| c452e28 | INFO `mux_sync`, the hold is a stated assumption | 0 | 0 |
| With the check | CAUTION `Ac_cdc15`, `violated`, with a trace | 0 | 1 |

It is no VIOLATION, because a caller can keep the data stable although the
module does not enforce it. The other E2 counts of svlens did not change:
errors in 39 of 50 variants, errors or warnings in all 50, and no error in the
seven references. This handshake is now the one reference with a warning.

## RTL that others wrote

Before the check existed, Yosys and ABC pdr decided for 63 payload transfers
whether the payload can change after the last edge of the capturing clock before
a capture. Inputs were free. Clocks moved freely, but never rose together.
Registers without a reset started at 0.

* 17 transfers are held: 11 of PULP common_cells and 6 of the rtl-buddy-cdc
  fixtures.
* 14 are held only if a new request waits until the old acknowledge has fallen.
  Their modules do not enforce that. 13 belong to fixtures that rtl-buddy-cdc
  expects to pass.
* 32 are not held: 6 of the rtl-buddy-cdc fixtures, and 26 versions of the one
  E2 handshake.

A report of the hold is a `violated` `hold_check` of svlens, `cdc.not_held` of
checkrtl, or CDC-012 of rtl-buddy-cdc. "Any" is any error or warning about the
transfer.

| Tool | Not held (32): hold / any | Waiting needed (14): hold / any | Held (17): error / any | Not read |
|---|---:|---:|---:|---:|
| svlens with the check | 31 / 32 | 14 / 14 | 1 / 5 | 0 |
| svlens c452e28 | 0 / 8 | 0 / 3 | 12 / 12 | 0 |
| checkrtl 83f54d3 | 20 / 29 | 0 / 4 | 0 / 0 | 11 |
| rtl-buddy-cdc 0.8.2 | 30 / 32 | 0 / 0 | 3 / 9 | 0 |

No verdict of svlens contradicts a proof. Of the 17 held transfers, 12 are
`proven` and 5 are `unproven`. `cc_cdc_2phase_clearable` has too many states
and keeps its VIOLATION. Four rows of two rtl-buddy-cdc fixtures are CAUTIONs:
three start from registers without a reset, and one uses an acknowledge after a
single stage. checkrtl could not read the PULP modules with `read_verilog`. With
`read_slang` it reads all 63 and reports every one as `cdc.logic`.

## Generated handshakes

A generator writes four-phase, two-phase and state machine handshakes in many
coding styles and plants up to two of 23 kinds of mistakes. The label comes from
a simulation, not from the generator. The table has 2,000 designs of a seed that
was not used during development. In 775 the simulation saw the payload change
near a capture. 1,014 have no mistake and showed no change. The other 211 have a
mistake that the simulation did not show, and are left out.

| Tool | Changing (775): hold / error / any | Held (1,014): hold / error / any |
|---|---:|---:|
| svlens with the check | 775 / 557 / 775 | 0 / 128 / 154 |
| svlens c452e28 | 0 / 602 / 602 | 0 / 828 / 828 |
| checkrtl 83f54d3 | 95 / 301 / 301 | 88 / 347 / 347 |
| rtl-buddy-cdc 0.8.2 | 271 / 278 / 523 | 174 / 324 / 484 |

For checkrtl, 471 designs were rewritten with the same meaning, because its
reader does not accept `return` or `inside`. rtl-buddy-cdc gave the same results
with and without `set_input_delay`.

153 of the 154 findings of svlens on held designs have one of two reasons. In 90
designs a register that the transfer needs has neither a reset nor an initial
value. In 63 the capture depends on an input pin that passed a single flop. In the
826 held designs that reset both sides and have no such pin, svlens reports none,
checkrtl 289, rtl-buddy-cdc 395 and c452e28 670. This subset was chosen after
looking at the results of svlens.

## Handshakes with several resets

A second generator takes a correct handshake and draws the reset of each side
at random: an asynchronous or synchronous pin, a synchronizer, a gate or a scan
mux, often with a second reset that is used directly or through flops. Each
design has a twin whose sender does not wait for the acknowledge. The table has
300 pairs from two seeds that were not used to correct the reset rules of
svlens.

| Tool | Broken (300): hold / any | Correct (300): hold / any |
|---|---:|---:|
| svlens with the check | 300 / 300 | 0 / 0 |
| svlens c452e28 | 0 / 0 | 0 / 0 |
| checkrtl 83f54d3 | 0 / 21 | 0 / 21 |
| rtl-buddy-cdc 0.8.2 | 288 / 300 | 9 / 21 |

In all 2,400 pairs of these seeds svlens proves the correct design and has a
counterexample for the broken one. checkrtl lists 279 transfers of each kind as
safe as long as the data is held, which is what c452e28 says about all of them.

## Handshakes with clock enables and clock gates

A third generator gives each side at random a clock enable or a clock gate with
a latch, for all its flops, only its state or only its synchronizer. A pin, a
sampled pin or a divider drives it. Resets are asynchronous, synchronous,
synchronized, or replaced by initial values. The broken twin is made as above.
The table has the 400 pairs of a seed that was not used to develop the gate
rules of svlens.

| Tool | No gate, broken (234): hold / any | No gate, correct (234): hold / any | Gate, broken (166): hold / any | Gate, correct (166): hold / any |
|---|---:|---:|---:|---:|
| svlens with the check | 234 / 234 | 0 / 57 | 166 / 166 | 0 / 54 |
| svlens c452e28 | 0 / 234 | 0 / 234 | 0 / 166 | 0 / 166 |
| checkrtl 83f54d3 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| rtl-buddy-cdc 0.8.2 | 209 / 234 | 0 / 25 | 155 / 166 | 0 / 11 |

svlens proves all 400 correct designs and has a counterexample for every broken
one. 185 of the proofs carry a condition: initial values instead of a reset, or
an enable pin that no synchronizer has settled. In 74 of them the load waits for
a synchronizer stage that svlens recognizes, and the row is an INFO that names
the condition. The other 111 keep their VIOLATION: 41 rely on initial values,
and 70 only on such a pin. rtl-buddy-cdc has fewer findings on the correct
designs, 36.

The SDC file for the tables of this section and the one before it declares the
two clocks and no input delays.

## Common RTL styles

A finding on correct RTL costs its reader time. Another generator writes small
correct designs the way ordinary RTL looks: pulse, level and reset synchronizers,
handshakes, a Gray pointer, a FIFO, and a synchronized select or clock enable.
They differ in Verilog-95 or SystemVerilog, resets, initial values, delays,
attributes, and how the stages are written. In a broken twin the logic behind the
first synchronizer reads the source register itself. The table has 400 designs of
a seed that was not used during development. 294 of them can have such a twin.

| Tool | Correct (400): error / only a warning | Broken (294): a new error |
|---|---:|---:|
| svlens with the check | 1 / 37 | 294 |
| svlens c452e28 | 193 / 43 | 294 |
| checkrtl 83f54d3 | 0 / 0 | 294 |
| clockcross 0.1.0 | 0 / 0 | 294 |
| rtl-buddy-cdc 0.8.2 | 170 / 24 | 284 |
| Crux 0.1.0 | 117 / 69 | 281 |

A new error is one that the correct twin does not have. Findings about resets and
about inputs without a constraint are left out. checkrtl and clockcross are the
best here. The faults are plain ones: no data changes before its acknowledge, and
no pointer loses its Gray code. The error of svlens and four of its warnings are
handshakes in which some registers have no reset, but an initial value or no start
value at all. The other 33 warnings are sources that two clocks synchronize on
their own (`Ac_cdc11`). c452e28 reports those, too.

## Synchronizers in loops and vectors

A proof needs every synchronizer of a handshake, so svlens now recognizes more
ways to write one: stages in a `for` or `foreach` loop or a generate block, a
vector that synchronizes several bits, and an array with one shift register per
bit, also when each bit has a clock and a reset of its own. The number of stages
is known for all generated designs here.

| Generated synchronizers | c452e28 | With the check |
|---|---:|---:|
| Too few stages, or the first one is read (3,135): reported | 2,839 | 3,120 |
| Enough stages (2,916): VIOLATION | 2,007 | 910 |
| One register per bit, too few stages (1,041): reported | 1,041 | 1,041 |
| One register per bit, enough stages (2,959): VIOLATION | 2,690 | 682 |
| The same with a clock for each bit, too few stages (2,161): reported | 2,161 | 2,161 |
| The same with a clock for each bit, enough stages (2,339): VIOLATION | 1,661 | 0 |

Of the 15 that are not reported, ten are good: the flop that reads the first
stage is itself the second one. The other five feed a later stage back in front
of the first one, and svlens reports a CAUTION `Ac_cdc02`, as for a bus outside a
loop. The remaining VIOLATIONs on good designs have one of these reasons: a reset
of only some stages, logic between the stages, two always blocks that share a
loop, bits that skip a stage or trade places, a module that gives out its first
stage, or an array of single bits that is written bit by bit and read in a loop.

In seven CDC modules of PULP common_cells the VIOLATIONs fall from 13 to 2. Two
plain registers stand in for its `tc_sync` cell, which is in another repository.

## Gray-coded pointers

A bus may cross through flops if only one of its bits changes at a time. c452e28
knew a few ways to write such a pointer. svlens now proves it on the logic,
however the RTL is written. Three generators write pointers of two to four bits
with different counters, encoders, enables and resets, and change some of them
at random. A simulation decides for which pointers several bits change at one
edge. In 1,500 designs of a seed that was not used during development it saw that
in 300, and 630 are unchanged. The others are left out: a change without a
visible effect, a register with two drivers, or a data input as the clear.

| Tool | Several bits change (300): reported | Correct (630): reported | Not read |
|---|---:|---:|---:|
| svlens with the check | 298 | 1 | 0 |
| svlens c452e28 | 300 | 603 | 0 |
| checkrtl 83f54d3 | 0 | 0 | 0 |
| rtl-buddy-cdc 0.8.2 | 227 | 368 | 90 |
| clockcross 0.1.0 | 183 | 109 | 112 |
| Crux 0.1.0 | 4 | 0 | 112 |

"Reported" is any error or warning about the pointer or its synchronizer, except
for resets and for inputs without a constraint; those of svlens are CAUTIONs.
rtl-buddy-cdc turns a register with two asynchronous controls into a black box,
which counts as not read. svlens takes every asynchronous clear for a reset, and in
the two pointers that it passes, a data input reaches that clear through a
register. The correct pointer that it reports has neither a reset nor an initial
value.

## Checks of the verdicts

* Traces: a script drives the RTL with the edges and inputs of a trace in
  Verilator 5.032. It repeated 14,068 of 14,094 traces, among them all 83 of the
  rtl-buddy-cdc and E2 designs. Six of the others have an expression that Verilator
  evaluates in another way than Yosys, and they repeat on the Yosys netlist. In 19
  a register has a second asynchronous control beside its reset
  ([Reading a trace](../schema/cdc_report.md#reading-a-trace)); one of these traces
  lacks an input that it needs. In the last one the script drives a clear at the
  wrong level. The script forces the old values that a trace reads, so it does not
  tell whether two of them can occur together.
* Proofs: two separate searches of all states finished for 118,555 of 119,748
  proofs of generated designs. They contradict six, which all name an
  unsynchronized input in their `reason` and keep their VIOLATION. Ten more fail
  only if a flop stays metastable for a further period, which a verdict does not
  cover. Two more contradictions came from states that a search assumed after the
  reset, and are gone when it derives them. One of the searches finds no change for
  105 of 451,761 counterexamples. The RTL repeats all of these.
* Labels: in 50,400 generated designs, none that svlens calls held showed a
  change near a capture.
* Expressions: the model agrees with the evaluation by slang in all but 3 of 20,000
  random modules, and in these with Verilator.
* FIFO storage: a SAT solver finds that in 3,986 of 6,000 random FIFOs the storage
  can change while the FIFO is full. svlens passes none of these without a word:
  1,024 have `Ac_cdc13`, 1,393 a note that it could not decide, and 1,569 a
  VIOLATION. Of the 2,014 others, one has the note and none `Ac_cdc13`. 608 keep a
  VIOLATION, because the structure check does not take the memory for the storage of
  a FIFO. c452e28 has a VIOLATION for all 6,000.

## OpenTitan blocks

352 modules of the pinned top_earlgrey sources were each run as `--top`. Three
gave no report. A register counts again in the run of a parent.

| `hold_check` | Rows |
|---|---:|
| `violated` | 128 |
| `proven` | 2 |
| No bit of the payload reaches the destination | 67 |
| `unproven` | 1,420 |

The 128 were VIOLATIONs before and now have a trace. The 67 are INFO now, so the
VIOLATIONs fall from 1,618 to 1,551. The two proofs, in `lc_ctrl_kmac_if`,
depend on an unsettled input and keep their VIOLATION.

A trace shows what the RTL of a block allows. It is no confirmed bug of the chip:

* `pinmux_wkup` (24 rows): software can write a detector register again while
  the enable of the detector passes its synchronizer. The RTL comments assume
  that it does not.
* `prim_fifo_async` with a depth of two: the read pointer comes back from the
  write clock without a synchronizer. This is the known defect of P069, P078 and
  P079 in the [audit](../../bench/opentitan/cdc_audit/README.md).

A run of the whole chip has 2,799 rows and decides only 24 of them, which no
payload bit reaches. The others stay `unproven`, because the bus logic is in the
cone of every control. Run a block as `--top` to decide more.

The VIOLATIONs of that run fall from 2,854 to 2,736: by these 24, and by 94 that
followed the side of a `? :` that a constant condition excludes. A Yosys netlist
of the receiving block has none of these paths either
([audit](../../bench/opentitan/cdc_audit/README.md)).

## Limits

* The generated handshakes have no FIFO and no third clock. The simulation used
  clock ratios up to 12 in both directions. Designs whose mistake only
  metastability can show were left out.
* svlens relates a gated clock to its source only for an AND or OR gate with a
  latch, as the [schema](../schema/cdc_report.md#payload-hold) describes. If only
  some flops of a side are behind another gate, such as one with a flop, or behind
  a clock mux, the transfer stays `unproven`.
* A proof does not cover the delay of the payload against its enable, glitches
  or metastability.
* The fixtures in `tests/cdc/hold` were written with the check and are not
  counted here.
