# Local accumulation and combinational feedback

An unconditional blocking write defines the accumulator before any guarded
update in [accum.sv](accum.sv). The guarded update reads that local value
or the preceding loop iteration. The initial source FF in the seeded
case still contributes when neither guard is true.

[loops.sv](loops.sv) contains five separate combinational cycles. A wire
outside each block reads the final accumulator value and feeds it back
through the initial assignment, the update data or the update condition.
Two more blocks read their own value before initialization.
Each cycle can be sensitized. For the initial-value loop set pick to zero
and seed to one. For the update loop use seed zero, pick one and data one.
For the condition loop also use seed zero, pick one and data one.
For the two direct reads, set pick and data to one. Each yields x = !x.
These are structural test inputs and must not be used as settling simulations.

[masked.sv](masked.sv) feeds a single cycle into seven receivers. AND
with zero, OR with one and a fixed multiplexer select each eliminate
its contribution. The alias exercises the same cut one hop upstream.
All four then sample only the independent guard FF. The three live
receivers include a signal with a second, unmasked read of the loop.
This ensures that a cut cannot silence another use of the same signal.

Run `python3 -B check_accum.py` with Yosys on PATH. It maps to single-bit
cells, checks for zero, one or five strongly connected components, then
traces each FF data pin to the first upstream FF outputs. The
[labels](accum.csv) record structural fan-in, including conditions, per
destination bit. The cycle labels refer to paths between FFs, with the
FF boundary terminating each trace. A source-free constant is not a
cycle. This oracle reads no CDC report.

Compile each file separately with top module `top`. Compare the
destination trace issues and edge coverage independently of CDC severity.
The source flops use src_clk and destinations use dst_clk. Acyclic cases
still contain unsynchronized clock-domain crossings.

[order.sv](order.sv) covers four more patterns. The saturating counter
uses an earlier local value as both guard and operand. Prefix OR reads
the preceding bit. The population count revisits a partial sum. The ECC
encoder writes parity bits after assigning the input word.

To compare with four original OpenTitan encoders between asynchronous
FFs, use [check_encoders.py](check_encoders.py). The Yosys check runs
independently of the optional svlens comparison. From the repository root
with the [pinned checkout](../../opentitan/README.md) installed, run

```sh
python3 -B bench/cdc_structural/routes/check_encoders.py bench/opentitan/.ot-src --svlens build-release/svlens
```

Each wrapper has an unsynchronized FF crossing. The path should be
complete even though the crossing still requires attention.

## Attribution

The small accumulator examples adapt lowRISC OpenTitan, Apache-2.0,
revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`.

* `hw/vendor/lowrisc_ibex/rtl/ibex_icache.sv:380-387,534-541,988-995`
  performs a guarded OR over selected cache ways, counts active fill
  buffers and selects a data slice. The selected data was narrowed to
  two bits. The counter is two bits, so four active buffers wrap to zero.
* `hw/ip/otp_ctrl/rtl/otp_ctrl.sv:363-384` primes error flags with FF
  state before combining partition errors. The seeded example adds an
  analogous initial word to the cache-way operation.
* `hw/ip/flash_ctrl/rtl/flash_ctrl.sv:902-913` uses a saturating update.
* `hw/ip/prim/rtl/prim_arbiter_ppc.sv:82` and
  `hw/ip/prim/rtl/prim_packer.sv:55` use prefix and sum updates.
* `hw/ip/prim/rtl/prim_secded_64_57_enc.sv:13-20` updates parity lanes
  after initializing the entire output.
