# Fixed array reductions

[lanes.sv](lanes.sv) is an original two-clock fixture. Each row holds a
bit from each source FF. The array methods `.or()`, `.and()` and `.xor()`
combine corresponding bits across rows. Masking the result keeps exactly
one launch FF. The `blocked` output includes a forced zero in an AND
reduction. The `both` output depends on both launch FFs.

[labels.csv](labels.csv) covers all 16 pairs of two launch FFs and eight
capture FFs. A 1 means that changing a bit of that launch FF alone can
change the next captured value. Every live asynchronous pair in this
fixture lacks a synchronizer. Score `Ac_cdc01` alerts per pair, counting
CAUTION and VIOLATION as alerts. INFO exclusions are quiet. A missing
positive is a miss. Report failed analysis separately.

Run the following in this directory with Verilator on PATH.

```sh
python3 check_labels.py
svlens cdc --top top lanes.sv --sdc ../clocks.sdc --strict --format json -o reports
```

The first command uses the [shared checker](../check_lanes.py) to simulate
every four-bit launch value. It compares each
capture with its four single-bit perturbations and checks the labels
independently of svlens. This exhausts the binary input space of the
combinational logic. It does not simulate metastability or establish
timing margins. The second command should report eight violations and
exit with status 8.
