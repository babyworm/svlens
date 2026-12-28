# Open output pins

These original circuits reproduce an ambiguity found in the [OpenTitan SRAM arbiter](https://github.com/lowRISC/opentitan/blob/ed044fc9760bdf9fc075d0015ba1db07fa075355/hw/ip/prim/rtl/prim_sram_arbiter.sv#L113-L119). An unused output and two pending error checks use the same explicit open syntax. Both need review. Comments have no effect on the expected warnings.

`labels.json` enumerates every child output in `pins.sv`. Its one-based source coordinates were read from the RTL. An explicit open points to the name inside `.port()`. An empty positional slot points to its terminating comma or closing parenthesis. A missing port has no token, so its location is the instance name. An empty argument list omits every port. The controls include shorthand `.port`, wildcard `.*`, and a named open overriding a wildcard.

The `macro_pins` cases point to the original spelling in a macro body or argument. The location for `u_pasted.busy` is `null` because the macro joins `bu` with `sy`. That pin is open, but its identifier has no single source location. The warning should retain its declaration and omit the open site.

Run `python3 check_oracle.py` with Yosys on PATH. Yosys checks all 34 pin connections before flattening or optimization. The script also checks the labeled source tokens. Yosys can discard the distinction between an empty final slot and an omitted port, so the syntax labels come from RTL inspection. These labels describe connectivity and leave design intent undecided.

Run `svlens conn pins.sv --top open_pins --format all -o out` and repeat for `edge_slots`, `wildcard_pins` and `macro_pins`. The regression in `tests/test_conn_diagnostics.py` uses the labels without requiring Yosys.
