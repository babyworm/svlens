# Earlgrey direct paths through array ports

[expected.csv](expected.csv) describes 260 direct endpoint pairs and 14,472 source-bit to destination-bit correspondences in two parts of [OpenTitan Earlgrey](https://github.com/lowRISC/opentitan/tree/ed044fc9760bdf9fc075d0015ba1db07fa075355). The fixed inventory comes from RTL independently of svlens reports. An empty prediction set therefore misses all 260 positive pairs.

Each CSV row describes a contiguous one-to-one copy. For every `i` from zero through `width - 1`, bit `source_low + i` feeds bit `dest_low + i`. Offsets start at the packed right bound of the rightmost unpacked element. Thus element 0 of a three-element `[0:2]` request array occupies offsets 214 through 320.

## Scope and controls

For each family the grader crosses all its listed sources with all its listed destinations. The USB family includes one additional window source as a control. A negative means there is no direct bit copy between these particular port boundaries. Arbitration, feedback and protocol dependencies can still exist.

| Path family | Candidate pairs | Direct | Controls | Bit correspondences |
| --- | ---: | ---: | ---: | ---: |
| Crossbar requests to host FIFO | 41 × 41 | 41 | 1,640 | 4,337 |
| Crossbar requests to socket | 41 × 19 | 41 | 738 | 4,387 |
| Crossbar responses from host FIFO | 41 × 41 | 41 | 1,640 | 2,706 |
| Crossbar responses from socket | 19 × 41 | 41 | 738 | 2,706 |
| USB register write data | 3 × 48 | 96 | 48 | 336 |

The [main crossbar](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/top_earlgrey/ip/xbar_main/rtl/autogen/xbar_main.sv#L335-L456) connects 41 device slots to 19 sockets. The [host FIFO input](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/tlul/rtl/tlul_socket_m1.sv#L89-L131) shifts the request ID and inserts a constant host index. A two-host socket preserves 106 of 107 request bits. A three-host socket preserves 105. The 66 response bits keep their order.

The [USB register block](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/usbdev/rtl/usbdev_reg_top.sv#L83-L144) routes socket word 1 to the register adapter. Both that FIFO output and the aggregate socket output carry the four write fields of each of 12 endpoints. Word 0 goes to the window. This checks write data wiring regardless of which write enable is active.

These repeated boundaries share logic. The 5,064 candidate pairs are a targeted structural regression, with 4,804 direct-copy controls. They provide no estimate for the rest of the design, approximate paths, clock safety or transaction reachability.

## Grade a report

Run in this directory with Python 3.10 or later. Grading needs only the standard library and the fixed CSV. Use a full, unfiltered `svlens conn --top top_earlgrey --format json` report generated with the [OpenTitan benchmark setup](../README.md). For large reports, keep the CLI's original JSON indentation so rows can be read one at a time.

```sh
python3 grade.py /path/to/connect_report.json > score.json
python3 grade.py /path/to/connect_report.json --strict
python3 test_paths.py
```

A direct endpoint match counts once. `exact_pairs` additionally requires all explicit bit ranges with no extra, duplicate or missing correspondences. A direct row without usable ranges appears in `unmapped`. An approximate-only row cannot satisfy a direct label. The JSON lists missing, extra and inexact pairs. `--strict` returns 1 for any such discrepancy. The tests exercise an empty report, a wrong USB FIFO, incorrect host and slot choices, ID shifts, duplicates, missing evidence and approximate paths.

## Verify against the original RTL

Use a local checkout at revision `ed044fc9760bdf9fc075d0015ba1db07fa075355` and Yosys with the Slang plugin. No RTL or synthesis output is bundled.

```sh
python3 check_oracle.py /path/to/opentitan --yosys /path/to/yosys
```

The script checks [seven source hashes](sources.sha256), extracts the relevant types and assignments into a temporary circuit and resolves Yosys wire IDs through buffers. The source and destination boundaries follow the indexed FIFO port bindings. The temporary circuit excludes the FIFO internals and sequential behavior. It also swaps two crossbar slots and reroutes the USB register data to the window in separate in-memory mutations. These must change exactly 8 and 96 CSV ranges respectively. To review regenerated labels separately, add `--output regenerated.csv`.
