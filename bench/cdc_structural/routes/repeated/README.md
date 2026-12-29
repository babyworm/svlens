# Repeated assignment patterns

Two independent producers register one bit each on `src_clk`. Each of
eight wirings drives a child input of eight bits. A single receiver FF
samples one selected bit on the unrelated `dst_clk`. No synchronizer
intervenes. The literal and concatenation cases are controls for repeated
assignment patterns.

[labels.csv](labels.csv) gives the producer of every receiver bit in order
from the right bound. An ascending declaration maps offset zero to index
7. A zero denotes a constant. Each of the two possible producers is scored
separately at the child pin and at the capture FF. There are 60 connected
and 68 absent pairs at each boundary, including four constant captures.
An alert alone cannot establish that its route is displayed correctly.

Run the following from the repository root. The first command needs Yosys
with the Slang plugin. It checks the eight input lanes in each netlist,
both source registers, the receiver D pin and clock identities. The other
commands check the connection report and trace, CDC alerts and graph steps
against the fixed labels.

```sh
python3 bench/cdc_structural/routes/repeated/check_repeated.py
python3 tests/test_conn_arrays.py build-release/svlens -k pattern_copy
python3 tests/test_cdc_routes.py build-release/svlens -k pattern_copy
```
