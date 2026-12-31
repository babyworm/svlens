"""Reproduce a task expansion stop and its in-budget control on real RTL."""
import csv
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def cases():
    source = (HERE / "top.sv").read_text()
    with (HERE / "limits.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    for row in rows:
        kind = row["kind"]
        for length in ("short", "long"):
            n = int(row[length])
            task = "mix"
            if kind == "call_depth":
                wrappers = []
                for i in range(n):
                    wrappers.append(f"task automatic outer_{i}(input logic a,b); {task}(a,b); endtask")
                    task = f"outer_{i}"
                text = "\n    ".join([*wrappers, f"always_ff @(posedge dst_clk) {task}(p, t);"])
                rtl = source.replace("always_ff @(posedge dst_clk) mix(p, t);", text)
            else:
                text = {"statements": "v = r; " * n,
                        "expression_depth": "v = " + "~(" * n + "r" + ")" * n + ";",
                        "expressions": "v = r; " + "v = v | v; " * n}[kind]
                rtl = source.replace("v = r; v = v ^ l;", text.rstrip())
            yield rtl, task, kind, int(row["limit"]) if length == "long" else None, row["data"]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        for design, _, cause, limit, data in cases():
            expected = "p_i ^ t_i" if data == "xor" else "p_i"
            tb = f"""
module tb;
    logic src_clk=0, dst_clk=0, p_i, t_i;
    wire q;
    top dut(.*);
    initial for (int i=0; i<4; ++i) begin
        {{p_i, t_i}} = i[1:0];
        #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        if (q !== ({expected})) $fatal(1, "bad receiver at %d", i);
    end
endmodule
"""
            Path(tmp, "top.sv").write_text(design + tb)
            subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "test", "top.sv"], cwd=tmp, check=True)
            subprocess.run(["vvp", "test"], cwd=tmp, check=True, timeout=5)
            print(cause, limit, data)
