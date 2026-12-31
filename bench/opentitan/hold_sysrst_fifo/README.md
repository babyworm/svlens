# Earlgrey sysrst timer FIFOs

On OpenTitan `ed044fc9760bdf9fc075d0015ba1db07fa075355`, a single
acknowledged write of `0x1234` to the auto-block timer leaves its AON
copy at zero in the schedule below. Changing one operand of the Gray
decoder makes the same transaction reach that timer.

## Reproduce

Prepare the [pinned filelist](../README.md) and put Yosys with Slang on
PATH. Run from the repository root.

```bash
b=bench/opentitan/hold_sysrst_fifo
python3 -B "$b/sysrst_fifo.py" build/sysrst-fifo
python3 -B -m unittest discover -s "$b"
diff -u "$b/expected.csv" build/sysrst-fifo/observed.csv
```

The [extractor](sysrst_fifo.py) checks [source hashes](sources.sha256)
and elaborates the actual `sysrst_ctrl` independently of svlens. It
generates relative filelists, Yosys scripts, logs, the netlist and a
temporary modified FIFO in the output directory. The upstream checkout
stays unchanged. Keep lowRISC attribution and licenses with redistributed
RTL or netlists.

## Why a write-clock signal reaches the read side

All 11 timer FIFOs instantiate `prim_fifo_async` with depth 2. At
`hw/ip/prim/rtl/prim_fifo_async.sv:265` the low bit of the decoded write
pointer is the XOR reduction of **the synchronized read pointer**.
The high bit comes from the synchronized write pointer. This creates a
combinational path from `sync_rptr.u_sync_2.q_o` in the configuration
domain through `fifo_wptr_sync_combi`, `empty_rclk` and `rvalid_o` into
the AON domain. The receiver is always ready.

[The inventory](expected.csv) covers three destinations per FIFO, the
binary read pointer, Gray read pointer and timer. The extractor checks
both source bits against the D cone of each bank and verifies clocks and
active-low asynchronous resets. For the four generated combo timers,
`dest` names the individual generate scope. `lsb` locates its 32-bit
slice in the packed `u_combo.cfg_combo_timer` vector. The 33 pairs share
11 senders, seven registered CSR strobes and one FIFO implementation.

## Reset and no-write proof

Both `u_sysrst_ctrl_aon.rst_ni` and `rst_aon_ni` must have asserted
together. From release onward, both stay inactive and
`u_sysrst_ctrl_aon.u_reg.reg_we` stays zero. Two Yosys SAT queries
establish the following invariant.

1. Both resets clear 198 pointer and synchronizer bits, seven `qe`
   strobes and 240 timer bits.
2. If these 445 bits are zero, every next value remains zero. The
   remaining state, including unreset FIFO storage, stays free. Since
   each bank's next value and its prior value are both zero, either
   clock may tick alone, both may tick or neither may tick.

Two `-falsify` queries show that either reset alone can leave the other
domain's state nonzero. In `two.vcd`, writes occur at steps 2 and 4.
Even with `reg_we` low from step 5, the original read-pointer synchronizer
changes from 00 to 01 to 11 at steps 10 through 12. A later idle window
alone cannot justify the reset invariant.

## One-write control

[The wrapper](write.sv) uses the pinned TL-UL command and data integrity
functions for a single `PutFullData` at offset `0x30`. Both runs use the
same inputs. They release reset after step 1, accept the request at
step 2 and return a successful `AccessAck` at step 3. The two FIFOs
present identical read data at step 6.

| Trace | Gray write pointer at 6 | Decoded pointer at 6 | Read valid at 6 | Timer at 7 and 8 |
| --- | --- | --- | --- | --- |
| `original.vcd` | 01 | 00 | 0 | 0 |
| `mutant.vcd` | 01 | 01 | 1 | 0x1234 |

The mutant changes only the XOR operand from `fifo_rptr_gray_sync` to
`fifo_wptr_gray_sync`. SAT proves the final timer values and generates
a witness for each run. The write controls advance both domains together
at each logical step. They demonstrate functional behavior at the IP
boundary for that schedule. They do not establish full-chip reachability,
physical clock ratios, metastability behavior or correctness of the
mutant under every possible transaction.
