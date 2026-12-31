# Replay Ibex CSR data-hold checks

Run from the repository root with the [pinned OpenTitan filelist](../README.md),
Python 3.10+, Yosys with Slang, and a built svlens executable.

```sh
python3 -B bench/opentitan/hold_ibex_replay/test_replay.py build/svlens
```

The test runs the [guard extractor](../hold_ibex_guard/README.md) in a fresh
temporary directory. It checks that the decoder's instruction bus still
occupies controls[32:1], proves CSR access requires the SYSTEM opcode, and
uses Yosys SAT to verify the generated Verilog against decoder.json. The
pinned ibex_csr primitive supplies the three receiver banks. Only its
assertion macro and corresponding include are removed. Generated RTL and
reports are discarded after the test.

[The wrapper](cut.sv) allows two independent LSU completion values selected
by a single sender FF. The remaining stall controls and write data are free.
Its variant also requests LSU access during CSR access. Both use asynchronous
10 ns and 13 ns clocks.

[The SAT check](capture.ys) shares every other pre-edge state bit and input
between two copies and sets the sender Q to opposite values. For each bank
it asks whether any D bit can then differ at one active edge outside reset.
The same RTL goes to svlens without waivers or protocol declarations.

| Case | SAT for MIE, MSCRATCH and DSCRATCH0 | Expected svlens result per bank |
| --- | --- | --- |
| Original decoder | UNSAT for each bank | INFO, proven, no enabled path |
| Forced LSU overlap | SAT for each bank | VIOLATION, violated with a trace |

This is a regression for a reduced control path. The sender abstracts
upstream arrivals. The test does not establish full-chip reachability,
physical timing, or stability across multiple edges.
