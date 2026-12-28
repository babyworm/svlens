# Earlgrey MIO output coverage

[expected.csv](expected.csv) lists all 47 multiplexed pads of
[OpenTitan at ed044fc](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355)
twice, once for data and once for output enable. Each row identifies
two FFs selectable under **different configurations** and their clocks.
The inventory comes from the RTL, independently of any svlens report.

This is a positive set for structural `Port_output` review. The 94
endpoints share a matrix. They do not represent 94 independent timing
failures. This set alone cannot estimate the false positive rate.

## What the proof covers

At the default `top_earlgrey` boundary, all 47 MIO outputs have a
7-bit selector and can reach all 72 peripheral lanes. The 24 dedicated
DIO pads are a separate bus, including USB. The test assumes awake
operation, sleep status clear and TAP straps 00. The default target
uses index 0 for all TAP signals. With JTAG selected, this can override
MIO0. The ASIC wrapper connects all 47 pads and places JTAG on indices
35 through 39. CW310 and Nexys Video wire only 0 through 18 and 24
through 33 to their pad rings. The CSV describes the default SoC top.

The [miter](miter.sv) proves the following equations on a combinational
cut of the actual netlist for every pad and every independent selector
combination. The candidate FF outputs and other peripheral lanes are free.

| OUTSEL | Selected output | Condition |
| --- | --- | --- |
| 0, 1, 2 | Drive low, drive high, high impedance | Code 2 sets both internal bits to zero |
| 3 | GPIO0 data and enable FFs | IO clock divided by four |
| 41, 54 | SPI host 1 SD0 enable is the inverse of CSB, CSB data follows the FF | Standard speed, IO clock divided by two |
| 65 | PWM0 data is the inverse of phase counter bit 15 | AON clock, enabled, non-inverted, zero delay, no blink, resolution 15, duty 0x8000 |

The IO clocks share a root and have different capture edges. AON has
a separate clock input. The proof checks selectable influence between
FF outputs and individual pads. It leaves full-chip reachability, timing
and glitches during reconfiguration open.

For each pad k the proof also checks that a successful unlocked register
write to byte offset `0x278 + 4*k` updates only that selector. It holds
otherwise. The extractor checks selector reset 2, write permission reset
1, sleep status reset 0 and the actual FF clocks and resets. With writes
inhibited **since pinmux reset**, and assuming awake mode and no strap
sampling, all outputs stay at code 2. Holding `reg_we=0` only during
observation permits an earlier configuration to persist. The structural
warnings do not establish activity during the no-write reset history.

## Reproduce

Prepare the [pinned checkout and Earlgrey filelist](../README.md),
Python 3.10+ and Yosys with Slang. Run from the repository root. The
Slang step can be skipped with an existing trusted flat netlist produced
by the same command. The optional `--checkout` verifies reviewed source
hashes and cannot establish the provenance of an external netlist.

```sh
b=bench/opentitan/pinmux_outputs
f=bench/opentitan/filelists/top_earlgrey.f
o=build/mio-check
mkdir -p "$o"
yosys -m slang -p "read_slang --top top_earlgrey --single-unit --ignore-assertions -F $f; flatten; write_json -noscopeinfo $o/net.json"
python3 -B "$b/prove.py" --net "$o/net.json" --checkout bench/opentitan/.ot-src --output "$o"
python3 -B "$b/test_outputs.py" -v
```

The main SAT query must succeed. The second query uses `-falsify` to
reject the wrong SPI polarity. When MIO0 selects 41 and CSB is high,
the enable is low. The expected counterexample appears in `polarity.json`.
Keep it and the generated `cut.json`, `prove.ys` and `prove.log`
outside the dataset.

## Optional report comparison

```sh
python3 -B "$b/grade.py" "$o/cdc_report.json"
python3 -B "$b/grade.py" "$o/cdc_report.html"
```

The grader reads the CDC report or the embedded report JSON. It checks
one `Port_output` caution per endpoint and both FF banks with their
clocks in the path and rationale. It accepts the generated SPI assignment
scope and the AON buffer alias. It exits nonzero for missing, duplicate,
extra or incomplete MIO evidence. It ignores DIO and other rules.

Using the same filelist, declarations and post-reset profile, the
earlier report contained 14 data and 4 enable endpoints. After the
output projection fix in `df470af`, both counts were 47. Both reports
identified both FF banks for every endpoint they reported. These counts
measure coverage of structural review hints across legal configurations.

To recreate the comparison profile, derive the [released window](../cdc_audit/top-earlgrey-window.md)
from the public inferred profile. Run the same command for each executable.

```sh
a=bench/opentitan/cdc_audit
sed '/-name u_flash_ctrl\.rst_ni /d; /-name u_flash_eflash\.rst_ni /d' "$a/top-earlgrey-inferred.sgdc" > "$o/released.sgdc"
echo 'reset -name u_dm_top.i_dm_csrs.rst_ni -value 0 -async' >> "$o/released.sgdc"
svlens cdc --single-unit --top top_earlgrey -F "$f" --format html -o "$o" \
  --declare "$a/top-earlgrey-declarations.yaml" --sgdc "$o/released.sgdc" \
  --data-hold-extra-steps 2147483647 --rtl-context
```

## RTL references

[sources.sha256](sources.sha256) pins the files under the checkout.
The pad and lane enums are in `hw/top_earlgrey/rtl/autogen/top_earlgrey_pkg.sv`
lines 545–618 and 653–701. The top connects the two buses at lines
1924–1948 and 2896–3041. The selected register block is
`hw/top_earlgrey/ip/pinmux/rtl/autogen/pinmux_reg_top.sv`.
The live mux and overrides are in `hw/ip/pinmux/rtl/pinmux.sv`
lines 198–213 and 326–340, and `pinmux_strap_sampling.sv` lines 243–273.
The FF sources are in `gpio.sv` lines 61–105, `spi_host_fsm.sv`
lines 455–494 and `pwm_core.sv` lines 74–112 with `pwm_chan.sv` lines 121–143.
