# Earlgrey TAP straps and JTAG reset paths

This optional Yosys SAT regression checks three properties of
OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355` at `top_earlgrey`.
It discovers the receiving FFs from the elaborated design without reading
a CDC report. The 26 receivers share one two-bit TAP selector and one
reset-manager source. The resulting 52 pairs are correlated observations.

## Replay

Prepare the [pinned checkout and filelist](../README.md), Python 3.10+
and Yosys with Slang. From the repository root run

```sh
b=bench/opentitan/hold_straps
python3 -B "$b/test_straps.py" -v
python3 -B "$b/straps.py" --output build/strap-check
(cd build/strap-check && yosys -Q -s strap.ys && yosys -Q -s reset.ys && yosys -Q -s postreset.ys)
```

The generator verifies the reviewed files in `sources.sha256`. For a
faster local replay, `--net PATH` accepts a trusted, flattened Slang
JSON netlist of the same checkout. Its provenance is the caller's
responsibility. The default run elaborates the filelist afresh. Preserve
upstream OpenTitan and vendor licenses when sharing generated netlists.

`pairs.csv` records the source, receiving FF, property and actual clock
and active-low reset pins. `load_bit` indexes the 26 reset miter outputs.
The RV and lifecycle JTAG blocks each have 13 FF banks using `trst_ni`.
Eleven per block sample on `tck_i`. The two TDO banks sample on `tck_n`,
the output of the scan-aware clock inverter. The clocks are identified
for review only.

## Strap storage

In `u_pinmux_aon.u_pinmux_strap_sampling`, assume `strap_en_i=0`,
`dft_sampling_en=0` and `rst_ni=1`. SAT proves both bits of `tap_strap_q`
hold at one rising edge for any prior value. The second proof derives
both enables from `u_pwrmgr_aon.i_fsm.strap_sampled=1` and the synchronized
DFT code Off. The boot pulse occurs in `FastPwrStateStrap` if sampling
has not yet occurred. Reset requests can clear the sampled flag.
Continuous sampling is active when the DFT code is On and the external
hold input is low.

Removing one assumption at a time produces `boot.json`, `dft.json` and
`reset.json`. Each witness changes both bits. State and lifecycle inputs
at the retained FFs are free, so reachability from cold boot remains
unchecked. Interval stability requires those assumptions at every
sampling edge and no intervening asynchronous reset.

## Reset path

The miter varies the final FF in `u_rstmgr_aon.u_aon_sys_io_div4` and
compares all 26 asynchronous load pins. Its two copies share every other
input and state. With the original scan connection, SAT proves equal
loads for all scan codes without strap or reset assumptions.
This `reset_blocked` check holds the TAP selector fixed. It leaves
open the indirect path through the selector's own asynchronous reset.

* In scan mode the reset manager selects `scan_rst_ni`. Both JTAG
  receivers also bypass their JTAG request in favor of `scan_rst_ni`.
* Otherwise the pinmux selects the external TRST pad in place of its
  internal reset. The TAP selection and debug gates remain in the cone.

The mutation drives only the pinmux scan copy On while other copies
remain Off. `split_rv.json` and `split_lc.json` each expose all 13 reset
loads of the selected TAP. This models inconsistent selects. The digital
proof cannot exclude glitches while select signals propagate or establish
safe reset release, clock timing or data capture.

## Both TAPs in reset

`postreset.ys` follows the indirect path on the same 26 receivers.
With scan Off (0101), SAT proves that the reset-manager output drives
the selector reset, `u_pinmux_aon.rst_ni` and `u_sysrst_ctrl_aon.rst_ni`
at the same level. These are aliases in this mode. Asserting that reset
low establishes selector 00 (`FuncSel`) and drives all 26 active-low
load pins low. If both sampling enables stay low from release onward,
every selector edge preserves 00. Both TAPs then stay in reset, even
if the reset-manager output changes again.

For a separate SGDC experiment, use these conditions from the pinmux
reset onward. The reset declaration identifies the initialization
event. Neither the selector nor the reset-manager FF is tied off.

```text
reset -name u_pinmux_aon.rst_ni -value 0 -async
set_case_analysis -name scanmode_i[0] -value 1
set_case_analysis -name scanmode_i[1] -value 0
set_case_analysis -name scanmode_i[2] -value 1
set_case_analysis -name scanmode_i[3] -value 0
set_case_analysis -name u_pinmux_aon.u_pinmux_strap_sampling.strap_en_i -value 0
set_case_analysis -name u_pinmux_aon.u_pinmux_strap_sampling.dft_sampling_en -value 0
```

An idle window after sampling is insufficient. With an arbitrary prior
selection, `warm_lc.json` and `warm_rv.json` release the selected TAP's
13 loads. From 00, either boot sampling (`boot_lc.json`) or continuous
DFT sampling (`dft_lc.json`) can select the lifecycle TAP in one step.
`scan_bypass.json` releases all 26 loads with scan On. These witnesses
use local state and input cuts. They do not establish which strap
settings the full boot sequence reaches.

The pinned top uses `pinmux_pkg::DefaultTargetCfg`. Both straps and
the JTAG pins use pad index zero. A chip wrapper can assign distinct
pads and must be elaborated separately before applying these results.
