"""Prove TL-UL error and GPIO write-enable dependencies in a pinned local OpenTitan checkout."""

import argparse
import hashlib
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .check_gaps import HERE, compare, executable, run_svlens, support
else:
    from check_gaps import HERE, compare, executable, run_svlens, support

# The request layout comes from tlul_pkg::tl_h2d_t at the pinned revision.
ERROR = {15, 16, 54, 55, 56, 57, 58, 59, 98, 99, 103, 104, 105, 106}
WRITE = ERROR | set(range(8, 15)) | set(range(60, 90))
SOURCE = "top_earlgrey.u_xbar_peri.tl_gpio_o[106:0]"
DEST = "top_earlgrey.u_gpio.u_reg.u_ctrl_en_input_filter.we"

ERROR_RTL = """
module src(input logic [106:0] d, output tlul_pkg::tl_h2d_t q);
  assign q = tlul_pkg::tl_h2d_t'(d);
endmodule
module sink(input logic d, output logic q);
  assign q = d;
endmodule
module top(input logic [106:0] bus, output logic result);
  tlul_pkg::tl_h2d_t req;
  wire err;
  src tx(bus, req);
  tlul_err u_err(.clk_i(1'b0), .rst_ni(1'b1), .tl_i(req), .err_o(err));
  sink rx(err, result);
endmodule
"""
ERROR_PROBE = """
module changed(input wire [106:0] bus, flip, output wire diff, wired);
  top a(bus, );
  top b(bus ^ flip, );
  assign wired = a.tx.q == bus;
  assign diff = a.rx.d ^ b.rx.d;
endmodule
"""
WRITE_PROBE = """
module write_pin(input wire clk_i, rst_ni, input wire [106:0] bus, output wire accepted);
  gpio_reg_top u (.clk_i, .rst_ni, .tl_i(tlul_pkg::tl_h2d_t'(bus)), .tl_o(), .reg2hw(),
                  .hw2reg('0), .intg_err_o(), .devmode_i(1'b1));
  assign accepted = u.u_ctrl_en_input_filter.we;
endmodule
module changed(input wire clk_i, rst_ni, input wire [106:0] bus, flip, output wire diff);
  wire original, alternate;
  write_pin a(clk_i, rst_ni, bus, original);
  write_pin b(clk_i, rst_ni, bus ^ flip, alternate);
  assign diff = original ^ alternate;
endmodule
"""
# Reset both copies with identical requests. Toggle just one bit after release.
RESET = (
    "-seq 2 -set-at 1 rst_ni 0 -set-at 1 bus 0 -set-at 1 flip 0 -set-at 2 rst_ni 1 -prove-skip 1 -set-at 2"
)


def stage(checkout, tmp):
    files = []
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, rel = line.split()
        data = (checkout / rel).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Wrong OpenTitan revision at {rel}")
        name = Path(rel).name
        if name in {"top_earlgrey.sv", "gpio.sv"}:
            continue  # Check the enclosing pin bindings without elaborating the SoC.
        (tmp / name).write_bytes(data)
        if not name.startswith("prim_assert"):
            files.append(name)
    return files


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path)
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--svlens", help="Run the isolated TL-UL error checker")
    parser.add_argument("--report", type=Path, help="Existing top_earlgrey connect_report.json")
    parser.add_argument("--strict", action="store_true", help="Fail on missing or extra svlens evidence")
    args = parser.parse_args()
    yosys = executable(args.yosys)
    ok = True
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        files = stage(args.checkout, tmp)
        common = files[: files.index("tlul_err.sv") + 1]
        (tmp / "probe.sv").write_text(ERROR_RTL + ERROR_PROBE)
        bits = support(yosys, tmp, [*common, "probe.sv"], 107, ["diff"])
        if bits != [ERROR]:
            raise ValueError(f"tlul_err support mismatch: {bits}")
        print("Verified tlul_err.err_o on 107 source bits, 14 dependencies")
        if args.svlens:
            (tmp / "probe.sv").write_text(ERROR_RTL)
            rows = run_svlens(executable(args.svlens), tmp, [*common, "probe.sv"])
            ok &= compare(rows, "top.tx.q[106:0]", ["top.rx.d"], [ERROR])
        (tmp / "probe.sv").write_text(WRITE_PROBE)
        bits = support(yosys, tmp, [*files, "probe.sv"], 107, ["diff"], setup=RESET)
        if bits != [WRITE]:
            raise ValueError(f"GPIO write support mismatch: {bits}")
        print("Verified GPIO .we after reset on 107 source bits, 51 dependencies")
    if args.report:
        sys.path.insert(0, str(HERE.parents[2]))
        from bench.opentitan.array_paths.grade import read_report

        ok &= compare(read_report(args.report), SOURCE, [DEST], [WRITE])
    if args.strict and not ok:
        raise SystemExit(1)
