# Earlgrey AON timer interrupts at the PLIC sampler

The two [labeled sources](expected.csv) stay at zero when both AON and IO
active-low resets have been asserted together and the timer bank has had
no writes since the first release. Both resets stay inactive during
observation. One accepted `INTR_TEST` write can break this invariant even
if no more writes follow. The evidence covers digital source stability.
It gives no guarantee about metastability, event delivery, configured
timers or reachability of an entire chip operating mode.

## Reproduce

Use the [OpenTitan setup](../README.md) to fetch
`ed044fc9760bdf9fc075d0015ba1db07fa075355` and generate the Earlgrey
filelist and generic primitives. Put Yosys with Slang and Icarus Verilog
on PATH. Tested with Yosys 0.71+50 and 0.72+34 and Icarus 14. Run from
the repository root.

```sh
b=bench/opentitan/hold_aon_irq
python3 -B "$b/check.py" --svlens build-release/svlens
```

Omit `--svlens` to run just the independent checks. Use `--output DIR`
with a fresh directory to retain the cuts, fault injections, proof logs
and optional CDC reports. The [source manifest](sources.sha256) pins
all reviewed inputs. The runner extracts only the life-cycle signal type
and code words into a temporary compilation unit. No upstream or generated
RTL is stored here.

## What the checks exercise

[The fixture](timer_irq.sv) starts at the decoded CSR write interface.
Each relevant strobe requires `reg_we`, the address hit and no error.
Watchdog control and threshold writes also require the lock to be open.
Address hits, lock, data, sleep and escalation inputs are free. The
fixture instantiates the upstream timer core, two W1C interrupt state
registers, the interrupt hardware, both two-stage IO synchronizers and
a two-lane PLIC gateway.

* [The checker](check.py) validates each tracked asynchronous zero load,
  its clock, both synchronizer stages and the PLIC sampler D inputs.
  It then replaces FF outputs with independent inputs. In `kept`, bits
  1–0 are timer enables, 3–2 interrupt state, 5–4 registered interrupts,
  7–6 first IO stages and 9–8 second IO stages.
* [Yosys SAT](prove.ys) proves that when `kept` and `reg_we` are zero,
  all ten D inputs are zero for all remaining inputs and all 159 other
  state bits. Any subset of the clocks may tick. Two more checks prove
  that writing 3 to `INTR_TEST` sets both state bits and that both IRQs
  then rise on the next AON edge with writes disabled.
* [Icarus replay](replay.sv) checks quiet cycles, a rejected write and
  all four accepted test patterns. The `intr_test_data` column activates
  just the named lane. The PLIC sees it after two IO edges and a PLIC
  sample. Three separate RTL mutations must fail the checks. They bypass
  `reg_we`, invert a reset value or duplicate the first IRQ input.
* The optional CLI check keeps both `Ac_cdc01` violations and their
  `direct_capture` tags. With all three premises it requires a default
  `reset_invariant` proof. Omitting either reset declaration or the
  no-write constraint must prevent that proof on both rows.

## Compare an Earlgrey report

Use the `released` report from the [Earlgrey replay](../cdc_audit/top-earlgrey-window.md#replay).
The public `hold_release.py --emit` command produces that SGDC profile.

```sh
python3 -B bench/opentitan/hold_aon_irq/grade.py build/earlgrey-window/released/cdc_report.json
```

[The grader](grade.py) also accepts a JSON array of crossings or can run
through `check.py --report FILE`. It requires one direct pair per labeled
source at `top_earlgrey.u_rv_plic.u_gateway.src_q`, a default proven
reset invariant and the reported reset and write assumptions. It accepts
the listed shared reset pins on the same RTL nets. It prints structural
categories separately and ignores unrelated pairs. It does not validate
other SGDC assumptions or the history of a real boot.

The two timer sources are PLIC IDs 152 and 153. The separate
[interrupt mask reference](../hold_irq_reset/README.md) supplies 114
more sources covering 145 lanes. These reuse sender proofs at the
[direct sampler](../hold_plic/README.md). The conditional receivers
`ia` and `ip_o` are outside this score.

## RTL anchors at the pinned revision

* `hw/ip/aon_timer/rtl/aon_timer_reg_top.sv` lines 260–409 and 471–520
  define the write gates and state and test register interfaces.
  `aon_timer.sv` lines 105–138, 190–220 and 248–294 connect them to
  `aon_timer_core.sv`, the interrupt logic and the IO stages.
* `hw/top_earlgrey/rtl/autogen/top_earlgrey.sv` lines 1848–1849 and
  1951–1969 connect the declared `u_sysrst_ctrl_aon` reset pins to the
  same nets as the timer resets. Lines 2105 and 2486–2487 connect the
  interrupt vector and identify the lanes. The gateway in
  `hw/ip/rv_plic/rtl/rv_plic_gateway.sv` lines 24–30 samples the inputs.
