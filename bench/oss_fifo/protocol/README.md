# Directed ZipCPU FIFO protocol simulation

The structural check flags the mutant with `Ac_cdc13`.
The two-state RTL simulation distinguishes the designs on the
**second read after a blocked write**. The original returns `0x1001`.
The mutant returns the rejected word `0xdead` even though its flags agree.

Run from the repository root with Python 3, Verilator 5.032, Make and a C++ compiler.

```sh
ulimit -c 0
python3 -m bench.oss_fifo.protocol.check
```

The runner shares the benchmark’s source and mutation helpers. It fetches
[the pinned upstream file](https://github.com/ZipCPU/wb2axip/blob/2e8d3bc2d26ddc33d1881022a2a2b9d3f0c16b9b/rtl/afifo.v).
For offline use pass `--source-dir DIR` containing `afifo.v`. Both paths verify
the pinned source digest.
The only change in `write_when_full` removes the full check at lines 150–151
from the memory write. The pointer guard at line 140 remains intact.

## Observed with default parameters

* Write period 10 ns, read period 14 ns, read clock offset 1 ns. A read request
  during empty leaves the first accepted word `0xaaaa` available.
* Both resets are asserted together at startup and again with unread data.
  Both releases leave empty high and full low. Only fresh data `0x1234`
  is read after the second reset, then empty returns high.
* With the consumer stalled, nine writes fit because the output register
  prefetches one word from the eight-entry RAM. The test pulses write for
  one cycle with `0xdead` while full. Both versions drain nine words, then
  signal empty and clear full. Only the mutant has a data mismatch.

The runner exits zero only if upstream passes and the mutant fails the
specific FIFO order assertion. Both traces print to stdout, including the
expected fatal assertion for the mutant.

This experiment assumes a request made while full must have no effect.
A producer that never requests a write while full avoids the trigger.
The upstream `FORMAL` option `F_OPT_DATA_STB` assumes full never asserts
(lines 368–379). This simulation runs without `FORMAL`. It checks one
stimulus and clock schedule. It cannot establish metastability behavior,
reset timing margins, or correctness for arbitrary traffic.
