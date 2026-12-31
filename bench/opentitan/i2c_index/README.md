# Earlgrey I²C index selection

A four-bit target counter (`bit_idx`) and a three-bit host counter
(`bit_index`) both select a bit to drive SDA. Only the host selection can
raise the SDA interference event in those branches. The two assignments
share a blocking temporary called `sda_temp`.

These labels describe one combinational step from FF Q pins to receiver D
pins in [OpenTitan ed044fc](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355).
The code in [selector.sv](selector.sv) is a small original reproduction.
The [source hashes](sources.sha256) identify the upstream RTL used for
comparison. No checkout or generated netlist is bundled.

## Expected connections

| Source | Own interference IRQ | Other I²C IRQs | Each of 47 MIO output-enable retention bits |
| --- | --- | --- | --- |
| Target `bit_idx[3:0]` | None | None | Bits 0, 1 and 2 |
| Host `bit_index[2:0]` | Bits 0, 1 and 2 | None | Bits 0, 1 and 2 |

[The FSM](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/i2c/rtl/i2c_fsm.sv#L370-L721)
uses `fmt_byte_i[bit_index]` in host states 7–9 before checking for
interference. Target states 32–34 select `tx_fifo_rdata_i[3'(bit_idx)]`
without setting the event. State 36 uses the full four-bit comparison
against 9 for acquisition. This guards against globally dropping bit 3.

The top routes SDA output enables through peripheral lanes 32, 34 and 36.
The pinmux adds three default choices, so selector codes 35, 37 and 39
can select the respective SDA enables. The [retention logic](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/pinmux/rtl/pinmux.sv#L275-L358)
can capture the inverted SDA value on sleep entry when override is off,
sleep is enabled for the pad, status is clear and mode is 3. Different
sources can require different configurations.

## Run the small cases

Use Python 3.10+, Icarus Verilog and Yosys with the Slang plugin. Run
from the repository root. The second command additionally exercises
the unmodified FSM in a local checkout.

```sh
b=bench/opentitan/i2c_index
python3 -B "$b/check_index.py"
python3 -B "$b/check_index.py" --checkout bench/opentitan/.ot-src
```

```python
from bench.opentitan.i2c_index.check_index import cases, top_pairs

name, rtl, pins = next(cases())
assert name == "shared"
assert pins["bit_idx", "intr_q"] == set()
assert pins["bit_idx", "mio_oe_retreg_q"] == {0, 1, 2}
assert pins["bit_idx", "acq_q"] == {0, 1, 2, 3}
assert sum(len(active) for src, dst, active in top_pairs()) == 855
```

[expected.csv](expected.csv) lists source Q offsets reaching each scalar
destination. A dash marks an absent path. `shared` uses the blocking
temporary. `direct` reads the same host expression directly in the
condition. The two must agree. In the `target` mutation only the host
index expression changes. The target counter must now reach the IRQ.

The reproducer samples a single enabled MIO, clears the previous IRQ
before each trial and uses a synthetic `acq_q` to observe the acquisition
condition. It excludes software writes, override and start detection.
With the original FSM the checker deposits the state and both indices,
sets `start_det` low and directly samples the event, inverted SDA and
acquisition valid outputs. It checks all seven selected states, 128 index
pairs, both SDA inputs and 64 independent pairs of one-hot bytes. This
gives 114,688 binary samples per design. It compares every value against
the selection rules and checks isolated bit changes against the labels.
Icarus 12.0 ignores the `unique` diagnostic qualifier. The selected state
values are distinct. Yosys-Slang independently checks support after
`proc; techmap; opt_expr; opt_clean`.

## Check the actual receiver pins

Use an existing flattened JSON netlist from the
[Earlgrey MIO audit](../pinmux_outputs/README.md) at the pinned revision.
The checker reads the netlist and extracts just the receiver logic. It
does not run a whole-chip build. Generating the netlist is unnecessary
for the small cases above.

```sh
python3 -B "$b/check_top.py" --checkout bench/opentitan/.ot-src --net /path/to/net.json
```

`top_pairs()` yields qualified register names and sets of live
`(source Q offset, destination D offset)` pairs. Across three controllers
there are 21 source bits, three IRQ D pins and 47 MIO retention D pins.
The 1,050 candidate connections include 855 positive and 195 negative
labels. Restricting this to each target counter and its own IRQ plus
the shared retention word leaves 423 positives and 153 negatives.
These counts share logic and do not measure independent CDC failures.

[check_top.py](check_top.py) checks FF shapes, clocks, resets and the
three enable lane bindings. It retains the actual IRQ state update,
override, output-enable inversion, pinmux and sleep-entry logic. The
verified Yosys 0.72+34 (`f91aacab1`) extraction contained 1,489 cells
before mapping. The checker traces mapped pins and runs a two-copy
[SAT comparison](miter.sv). Each copy gets the same other inputs.
Changing only unrelated index bits must leave every corresponding
receiver unchanged. With sleep entry allowed, the solver must find
a defined witness for each of 18 relevant source bits changing all
47 MIO D inputs together. Each host toggle also changes its own IRQ.
Target toggles preserve every IRQ.

A separate proof sets `pwrmgr_aon_low_power` to zero, as in the
[quiescent profile](../cdc_audit/top-earlgrey-inferred.sgdc#L80-L82).
The checker follows its binding to the pinmux sleep input and requires
every MIO D bit to equal its own prior Q for all index values. No new
MIO capture takes place under this condition. A structural connection
can still exist in other operating conditions.

FIFO data, synchronized SDA, software writes, sleep input, other MIO
peripherals and other FF outputs are independent inputs at the cut.
The witnesses show possible influence under those assumptions.
They do not establish reachability from reset, legal bus transactions,
multi-cycle behavior, metastability or clock-domain safety.
