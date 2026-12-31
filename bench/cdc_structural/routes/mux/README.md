# Which mux inputs reach one capture bit?

[mux.sv](mux.sv) has six one-bit launch registers on `src_clk` and one
receiver, `first_q`, on an unrelated `dst_clk`. [labels.csv](labels.csv)
gives the expected role of each launch FF at that receiver. Set `CASE` to
the integer in the first column. Score each source once per case.

| Role | Required evidence |
| --- | --- |
| data | A selected data lane reaches the receiver D input. |
| control | The launch affects a live mux select or the capture enable. |
| absent | No directed edge from this launch to the receiver. |

A data or control source must be able to change the next value of
`first_q` for at least one current FF state. An informational message
about an inactive lane does not justify drawing an edge to the receiver.

## Independent check

From the repository root with Yosys on PATH, run

```sh
python3 -B bench/cdc_structural/routes/mux/check_mux.py
```

The [checker](check_mux.py) uses the [Yosys pin reader](../check_wide.py)
before optimization can remove unused registers. It verifies launch
and capture clocks, launch D pins and the mux connections for the
captured lane. A mux feeding an enable passes the control role to its
inputs. It also evaluates the receiver D input over all 128 binary states
of the seven FFs in each case. Toggling one launch while holding the
other six FFs fixed must agree with the structural label.

The 48 labels comprise 13 data, 10 control and 25 absent pairs. For
example, a change in `c_q` affects `word[0]` in case 1 and has no effect
in case 0. Cases 3 and 4 keep the outer selector live while changing
whether the inner selector reaches the chosen bit. Cases 5 through 7
exercise constants, repeated lanes and one source in both arms.

## Scope

These are original reductions. Case 2 uses the packed configuration
selection pattern seen in lowRISC OpenTitan at revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`,
`hw/ip/flash_ctrl/rtl/flash_mp.sv` lines 160–184. It keeps only three
fields and uses the selected erase bit as an enable. In this example
`c_q` and `sel_q` control capture, `d_q` supplies the data, and the
other fields have no effect. The labels apply to these small circuits.
They do not establish full-chip behavior, timing or CDC safety.
