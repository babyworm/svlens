# Earlgrey arbiter control paths

A mask bit can select a payload without controlling every bit in the destination register. This benchmark checks **7,118 individual pin pairs** across the 19 `tlul_socket_m1` instances in Earlgrey's main crossbar. The inventory comes from the [41 RTL slots](../arbiter_paths/earlgrey_slots.csv) and the declared pin widths, so a tool can miss any pair without removing it from the denominator.

## Replay

Use Python 3.10 or later. The first command checks the labels offline. The second needs Yosys with Slang and an OpenTitan checkout at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Run from this directory.

```sh
python3 -B test_control.py
python3 -B check_control.py --checkout /path/to/opentitan --mutations --csv /tmp/arbiter-pins.csv
```

The checker validates [socket](../arbiter_paths/sources.sha256) and [crossbar](../array_paths/sources.sha256) hashes. It reuses the [crossbar cut](../arbiter_paths/earlgrey.md), frees the host payloads and device ready inputs, and compiles all 19 original instances in a temporary directory. Use `--yosys /path/to/yosys` if needed. The optional mutations wire mask bits to the write gate and spare data separately, then remove one hold path. Each fault must fail the original checks.

## Reading the labels

`check_control.labels()` yields the same rows as the verified CSV. The socket number identifies `u_sm1_<socket>`. Request and grant bit numbers are local host indices in the slot inventory. Other bit numbers use zero-based packed offsets. FF sources are Q pins and FF targets are D pins with asynchronous reset inactive.

The checker walks individual bit connections after `read_slang` and `proc`, before `opt_dff`. A path through a mux or demux select has role `control`. Other paths have role `data`. Both kinds may reach one pin (`both`). The functional label is `live` when a single source toggle changes the output with every other input fixed, `inert` when a structural path exists but no binary toggle can change the output, and `absent` when there is no path (`none`).

| Local comparison | Live | Inert | Absent |
| --- | ---: | ---: | ---: |
| Arbiter inputs to six control signals | 910 | 41 | 265 |
| Mask Q to request storage D | 5,460 | 0 | 52 |
| Mask Q to request pointer and reset-flag D | 0 | 0 | 130 |
| Request and response pointer and reset-flag Q to mask D | 130 | 0 | 130 |

### Arbitration

For each of the 16 two-host and three three-host arbiters, the checker exhausts all combinations of `request`, `mask_q` and internal `ready_i` (896 snapshots). It compares gate values with an independent lowest-set-bit priority model. The targets are [prefix, winner, grant, valid, mask_next and mask_d](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/prim/rtl/prim_arbiter_ppc.sv#L73-L103).

The last prefix bit equals the OR of the requests whether masked contenders exist or the fallback vector wins. All 41 mask-to-last-prefix pairs are structurally present and functionally inert. The low bit of `mask_next` is constant. The actual `mask_d` also accounts for a stall and holding the previous mask. Of 91 request-to-grant pairs, 0 are live with ready low, 66 with ready high and mask zero, and 91 with ready high and a free mask.

### Buffered sockets

For the 13 depth-two devices the checker reconnects ready to the request FIFO. It tries every binary assignment to requests, mask, read and write pointers and the reset flag (512 per socket). It checks write enable, pointer and mask updates, both device-ready values and both possible prior spare values. Request pointers and the reset flag affect mask D through ready. The corresponding response state has no path to mask D inside this cut. The CSV prefixes these groups with `req_` and `rsp_`.

Each storage row has 105 request bits and [one spare input](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_fifo_sync.sv#L32-L47) tied low by the socket. With both hosts requesting, complementary payloads and equal read and write pointers, mask 2 selects host 1. Toggling either mask bit selects host 0. Repeating for both rows witnesses all 5,460 payload influences.

The unreset spare D pins at offsets 0 and 106 can change from one to zero on a write. The [feedback muxes](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/prim/rtl/prim_fifo_sync.sv#L131-L147) hold Q otherwise. The mask reaches neither the spare input, the write enable nor the row selection. The checker traces all three and tests 26,624 spare D values, including prior Q equal to one. These 52 absent pairs need no assumption about initialization or synthesis removal.

All results concern one binary combinational step within the stated boundary. Arbitrary Q states and payloads may be unreachable or protocol-invalid. External feedback can create paths outside the cut. These labels establish no whole-chip error rate, timing guarantee or CDC safety claim.

[Compare svlens storage routes](comparison.md) against the 5,512 mask Q
and storage D combinations, including both spare bit positions in each FIFO.
