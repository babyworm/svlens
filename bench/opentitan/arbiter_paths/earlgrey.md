# Earlgrey crossbar arbitration

[earlgrey_slots.csv](earlgrey_slots.csv) enumerates the 41 device slots in the [main crossbar](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/top_earlgrey/ip/xbar_main/rtl/autogen/xbar_main.sv#L335-L456). The inventory comes from the generated RTL. Each row maps `u_s1n_<s1n>.gen_dfifo[device].fifo_d` to host `host` of `u_sm1_<sm1>` under `top_earlgrey.u_xbar_main`. The last columns give the host count and the device request/response FIFO depth. The host FIFOs all have depth zero.

The score checks whether `tl_d_o.a_valid` at bit 106 of the source can affect `tl_d_i.a_ready` at bit 0 of the destination. Every slot can affect itself. Pairs are grouped by the destination socket.

| Destination configuration | Sockets | Slots | Same socket | Different sockets |
| --- | ---: | ---: | ---: | ---: |
| Two hosts, device depth 0 | 3 | 6 | 12 | 234 |
| Two hosts, device depth 2, no pass-through | 13 | 26 | 52 | 1,014 |
| Three hosts, device depth 0 | 3 | 9 | 27 | 342 |
| Total | 19 | 41 | 91 | 1,590 |

## Reproduce

Run here with Python 3.10 or later. The SAT check uses Yosys with Slang and a local OpenTitan checkout at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. It verifies [socket hashes](sources.sha256) and [crossbar hashes](../array_paths/sources.sha256) and compiles a temporary RTL cut. The score reads an existing standard svlens JSON report for `top_earlgrey`. Large files must retain the original indentation for streaming.

```sh
python3 -B check_earlgrey.py /path/to/opentitan --yosys /path/to/yosys
python3 -B test_earlgrey.py
python3 -B earlgrey_score.py /path/to/connect_report.json --strict
```

The last two commands need only Python and repository files, plus the report for scoring. The tests cross-check both direct hops against the [independently flattened port inventory](../array_paths/expected.csv). No full-chip analysis runs here.

## What Yosys establishes

The cut keeps all 19 original M:1 instances, their parameter values and all 82 request/response assignments. Two copies receive the same history. Device ready is high and payloads are zero. The first step resets the sockets. The second is idle while the [buffered FIFOs](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/prim/rtl/prim_fifo_sync.sv#L62-L96) release their reset flags. Step three prepares arbitration priority. Step four compares the grants.

For every same-socket pair, a fixed one-bit toggle must change the selected grant. Only the destination requests service in the reference copy on step four. If the source has a higher index than the destination, the preceding host requests service on step three to rotate round-robin priority. Otherwise that step is idle.

One symbolic isolation proof covers all 1,590 ordered cross-socket pairs. Requests at steps three and four are free. Whenever no local request changes on step four, arbitrary changes outside the socket must leave its grants unchanged. An injected toggle leaking to a second socket must break this proof.

## Interpreting a full-chip report

An eligible coarse dependency counts once for the endpoint pair. An explicit range that excludes the target bit is listed under `other_bits` and gives no credit. Only an approximate row naming both single bits contributes to `bit_specific_tp`. Positional ranges and `selector_bits` can describe the same dependency. The score counts the union, with `both_tp` tracking overlap. A missing selector source bit gives only coarse evidence. `--strict` fails on missing, extra or inexact pairs, duplicate rows and direct-copy claims.

The oracle fixes a local boundary. Independent request toggles may be unreachable with actual host steering or protocol constraints. Shared upstream control or downstream feedback outside the cut may also create a real cross-socket dependency. Interpret FP and TN against the local isolation model. A flagged external path requires full-chip review before calling it a tool error. The score measures connectivity at these slots, without certifying protocol legality, timing or global coverage.
