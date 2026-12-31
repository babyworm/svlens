# Three-host arbitration dependencies

For all 19 sockets and the full-chip connectivity report, see the
[Earlgrey slot inventory and independent isolation check](earlgrey.md).

This probe uses the original OpenTitan [TL-UL socket](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_socket_m1.sv#L89-L181) and [round-robin arbiter](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/prim/rtl/prim_arbiter_ppc.sv#L67-L98). It checks whether one host's request can affect another host's grant, including requests from the same host. Each of two independent sockets uses three hosts and zero FIFO depths as in the [Earlgrey main crossbar](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/top_earlgrey/ip/xbar_main/rtl/autogen/xbar_main.sv#L723-L763).

## Reproduce

Use a local OpenTitan checkout at `ed044fc9760bdf9fc075d0015ba1db07fa075355`, Python 3 and Yosys with the Slang plugin. The scripts verify the ten files in [sources.sha256](sources.sha256) before working in a temporary directory. Only the two small test wrappers are included here.

```sh
cd bench/opentitan/arbiter_paths
python3 -B check_oracle.py /path/to/opentitan --yosys /path/to/yosys \
    --svlens /path/to/svlens --output /tmp/probe.json
python3 -B arbiter_score.py /tmp/probe.json --strict
python3 -B test_arbiter_paths.py
```

Omit `--svlens` and `--output` to verify the labels alone. The last two commands need only Python and, for scoring, the saved report.

## Evidence

[labels.json](labels.json) indexes rows by source and columns by destination. Slot `3*g+i` names `probe.bus[g].port[i].src`. Each source is `tl_d_o.a_valid` (bit 106), each destination is `tl_d_i.a_ready` (bit 0). There are 18 positive pairs within sockets and 18 negative controls across sockets. The two copies exercise the same logic.

Yosys checks two copies of the whole probe over three synchronous steps, with `async2sync` and synthesis defines. Step 1 resets both with no requests. Step 2 releases reset and supplies identical requests to both. Step 3 toggles just the selected source bit in one copy.

* A number in the matrix is the six-bit request vector in decimal for step 2. It moves round-robin priority when necessary. At step 3 only the destination requests service in the reference copy. The selected grant must differ between copies. For example, after an idle step, the third grant changes when requests `100` become `101`, `110` or `000`.
* A null cell requires the grant to remain identical for all request vectors at steps 2 and 3. The checker also suppresses the toggle and then leaks it into the other socket in separate mutations. Each mutation must falsify the corresponding claim.

The boundary fixes device ready high and all other payload fields low. These are bounded signal dependencies. No protocol-level legality, full-chip reachability or timing claim follows.

## Score

Every distinct source/destination pair counts once. A coarse dependency counts as a hit. Explicit ranges that exclude the selected bits are flagged and earn no credit. `bit_specific_tp` counts only approximate dependencies identifying both single bits, either as corresponding positional offsets or as a selector bit with destination offset zero. A selector with an unknown source bit counts as coarse evidence. Grants combine requests and state, so `direct_claims` records any claimed wire copies separately. `--strict` fails on missing pairs, extra pairs, conflicting ranges or direct claims. Unrelated ports and warnings are outside the score.
