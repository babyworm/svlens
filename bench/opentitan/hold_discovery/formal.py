"""Check the pinned SPI filter cone and its tool-friendly reduction with Yosys SAT."""

import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

if __package__:
    from . import discover
else:
    import discover


def original(ot, rows):
    # The SHA-256 checks in enumerate_paths guard these exact receiver ranges.
    source = (ot / discover.SPI / "spi_passthrough.sv").read_text().splitlines()
    lines = [
        """module capture(input clk_i, rst_ni, input [3:0] host_s_i, input [255:0] cfg_cmd_filter_i,
               output [1:0] value);"""
    ]
    for first, last in ((395, 395), (436, 438), (463, 471), (489, 518)):
        lines.extend(source[first - 1 : last])
    lines.append("""    assign value = cmd_filter;
endmodule

module cone(input clk_i, rst_ni, spi_clk_i, spi_rst_ni, serial_i,
            input write_i, input [2:0] bank_i, input [31:0] wdata_i,
            output [255:0] cfg, output [1:0] cmd);
    capture rx(spi_clk_i, spi_rst_ni, {3'b0, serial_i}, cfg, cmd);""")
    for r in rows:
        lines.append(f"""    prim_subreg #(.DW(1), .SWACCESS("RW"), .RESVAL(1'b0)) q{r["index"]} (
        .clk_i, .rst_ni, .we(write_i && bank_i == 3'd{r["bank"]}), .wd(wdata_i[{r["lane"]}]),
        .de(1'b0), .d(1'b0), .q(cfg[{r["index"]}]), .qe(), .qs());""")
    lines.append("endmodule")
    return "\n".join(lines)


def harness(frozen):
    # The index and the write enable are symbolic constants, so both a late write
    # and the same transaction without it must produce the expected two bits.
    gate = "write_i && !spi_rst_ni" if frozen else "write_i"
    expected = "preload" if frozen else "(preload || late)"
    return f"""
module witness(input clk_i, rst_ni, spi_clk_i, spi_rst_ni, input [2:0] serial_bit, output ok);
    (* anyconst *) logic [7:0] target;
    (* anyconst *) logic preload, late;
    wire write_i = spi_rst_ni ? late : preload;
    wire serial_i = target[serial_bit];
    wire [2:0] bank_i = target[7:5];
    wire [31:0] wdata_i = 32'd1 << target[4:0];
    wire [1:0] cmd, reduced;
    wire [255:0] cfg;
    cone rtl(.write_i({gate}), .cmd(cmd), .*);
    filter model(.cmd_filter(reduced), .*);
    logic sampled, previous, prior_bit;
    always_ff @(posedge spi_clk_i) begin
        sampled <= cfg[target];
        previous <= sampled;
        prior_bit <= cmd[target[0]];
    end
    wire [1:0] expected = {expected} ? {{target[0], !target[0]}} : 2'b00;
    assign ok = previous == preload && !prior_bit && cfg[target] == |expected &&
                cmd == expected && reduced == expected;
endmodule

module stable(input clk_i, input [2:0] bank_i, input [31:0] wdata_i, output ok);
    wire [255:0] cfg;
    cone rtl(.rst_ni(1'b1), .spi_rst_ni(1'b1), .spi_clk_i(1'b0), .serial_i(1'b0),
             .write_i(1'b0), .cmd(), .*);
    logic [255:0] before_write;
    always_ff @(posedge clk_i) before_write <= cfg;
    assign ok = before_write == cfg;
endmodule
"""


def check(folder, yosys, top):
    if top == "stable":
        # Arbitrary starting state. Preservation at one arbitrary CSR edge
        # implies stability over any number of these edges by induction.
        args = "-seq 2 -prove-skip 1 -set-at 1 clk_i 0 -set-at 2 clk_i 1"
    else:
        # One CSR edge before release, six SPI edges, one CSR edge, then capture.
        args = "-seq 19 -prove-skip 18"
        for t in range(1, 20):
            pins = {
                "rst_ni": t > 1,
                "spi_rst_ni": t > 3,
                "clk_i": t in (3, 17),
                "spi_clk_i": t in (5, 7, 9, 11, 13, 15, 19),
                "serial_bit": max(1, min(7, 9 - t // 2)),
            }
            for pin, level in pins.items():
                args += f" -set-at {t} {pin} {int(level)}"
    script = f"""read_verilog -formal -sv prim_subreg_arb.sv prim_subreg.sv cone.sv filter.sv harness.sv
prep -top {top} -flatten
clk2fflogic
opt_clean
sat -verify -prove ok 1 {args}
"""
    proc = subprocess.run(
        [yosys, "-Q", "-T", "-p", script],
        cwd=folder,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=120,
        check=False,
    )
    if proc.returncode != 0 or "SAT proof finished - no model found: SUCCESS!" not in proc.stdout:
        raise RuntimeError(proc.stdout[-2000:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ot", type=Path, default=discover.OT)
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--labels", type=Path, help="save validated labels for the reduced models")
    args = parser.parse_args()
    yosys = shutil.which(args.yosys)
    if not yosys:
        parser.error(f"Cannot find {args.yosys}")
    yosys = str(Path(yosys).absolute())
    rows = discover.enumerate_paths(args.ot)
    subprocess.run([yosys, "-V"], check=True)
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        for name in ("prim_subreg_arb.sv", "prim_subreg.sv"):
            shutil.copyfile(args.ot / "hw/ip/prim/rtl" / name, folder / name)
        (folder / "cone.sv").write_text(original(args.ot, rows))
        for frozen in (False, True):
            (folder / "filter.sv").write_text(discover.render(rows, frozen))
            (folder / "harness.sv").write_text(harness(frozen))
            check(folder, yosys, "witness")
            print(f"PASS bit 0..255 at beat 7 with optional preload and late write, frozen={frozen}")
        check(folder, yosys, "stable")
        print("PASS no accepted write and reset inactive preserve arbitrary CSR state")
    if args.labels:
        labels = []
        for r in rows:
            source = "filter." + r["source"].split(".u_reg.")[1]
            for fixture, label in (
                ("filter.sv", "changed"),
                ("filter_frozen.sv", "held"),
            ):
                labels.append(
                    {
                        "fixture": fixture,
                        "top": "filter",
                        "source": source,
                        "dest": "filter.cmd_filter",
                        "index": r["index"],
                        "hold": label,
                    }
                )
        discover.write_csv(args.labels, labels)


if __name__ == "__main__":
    main()
