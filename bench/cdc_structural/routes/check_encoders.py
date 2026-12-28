"""Verify four OpenTitan encoders between two FF banks with unrelated clocks."""
import argparse
import json
import subprocess
import tempfile
from pathlib import Path

ENCODERS = ((64, 57, ""), (72, 64, ""), (39, 32, ""), (22, 16, "hamming_"))


def check(rtl, svlens, n, k, kind):
    cell = f"prim_secded_{kind}{n}_{k}_enc"
    wrapper = f"""module top(input logic src_clk,dst_clk, input logic [{k-1}:0] din,
           output logic [{n-1}:0] captured);
    logic [{k-1}:0] src;
    wire [{n-1}:0] enc;
    always_ff @(posedge src_clk) src <= din;
    {cell} u(.data_i(src), .data_o(enc));
    always_ff @(posedge dst_clk) captured <= enc;
endmodule
"""
    with tempfile.TemporaryDirectory() as work:
        tmp = Path(work)
        (tmp / "top.sv").write_text(wrapper)
        (tmp / "enc.sv").write_bytes((rtl / f"{cell}.sv").read_bytes())
        script = ("read_verilog -sv enc.sv top.sv; prep -flatten -top top; "
                  "techmap; opt; scc -expect 0; check -assert")
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True)
        if svlens:
            cmd = [svlens, "cdc", "--top", "top", "enc.sv", "top.sv", "-q",
                   "--extended-checks", "--format", "html", "-o", "."]
            run = subprocess.run(cmd, check=False, cwd=tmp)
            if run.returncode not in range(255):
                raise RuntimeError(f"{cell} analysis failed with exit {run.returncode}")
            html = (tmp / "cdc_report.html").read_text()
            marker = '<script id="network-data" type="application/json">'
            net = json.loads(html.split(marker, 1)[1].split("</script>", 1)[0])
            nodes = net["nodes"]
            src, = [i for i, node in enumerate(nodes) if node["name"] == "top.src"]
            dst, = [i for i, node in enumerate(nodes) if node["name"] == "top.captured"]
            if nodes[dst].get("trace_issues") or not any(
                a == src and b == dst and not flags & 64 and steps
                for a, b, flags, *steps in net["edges"]
            ):
                raise ValueError(f"{cell}: incomplete FF path, {nodes[dst].get('trace_issues')}")
    print(cell, "no loop, complete FF trace" if svlens else "no loop")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="OpenTitan checkout")
    parser.add_argument("--svlens", type=Path, help="also check the CDC graph")
    args = parser.parse_args()
    for params in ENCODERS:
        check(args.checkout / "hw/ip/prim/rtl", args.svlens and args.svlens.resolve(), *params)
