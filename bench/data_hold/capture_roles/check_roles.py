"""Check a selected data-hold bit's role at each receiver D pin."""

import json
import subprocess
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory

# A direct wire or a mux (select, data when 0, data when 1), in din coordinates.
Pin = int | tuple[int, int, int]


@dataclass(frozen=True)
class Case:
    name: str
    expr: str
    width: int
    pins: tuple[Pin, Pin]
    separate: bool = False

    def rtl(self, local=False):
        last = self.width - 1
        hi = last - int(self.separate)
        select = "logic sel;" if self.separate else ""
        save = f"sel <= din[{last}];" if self.separate else ""
        clock = "src_clk" if local else "dst_clk"
        return f"""module top(input logic src_clk, dst_clk, input logic [{last}:0] din,
           output logic [1:0] q);
    logic [{hi}:0] payload;
    {select}
    always_ff @(posedge src_clk) begin
        payload <= din[{hi}:0];
        {save}
    end
    always_ff @(posedge {clock})
        q <= {self.expr};
endmodule
"""

    def source(self, i):
        return "sel" if self.separate and i == self.width - 1 else f"payload[{i}]"

    def roles(self):
        labels = {}
        for j, pin in enumerate(self.pins):
            if isinstance(pin, int):
                labels[self.source(pin), f"q[{j}]"] = "data"
            else:
                s, a, b = pin
                for i in s, a, b:
                    labels[self.source(i), f"q[{j}]"] = "control" if i == s else "data"
        return labels


def cases():
    for name, separate, s in (("separate", True, "sel"), ("high", False, "payload[4]")):
        pins = ((4, 0, 2), (4, 1, 3))
        yield Case(name + "_index", "payload[{" + s + ",1'b0} +: 2]", 5, pins, separate)
        yield Case(
            name + "_mux", s + " ? payload[3:2] : payload[1:0]", 5, pins, separate
        )
    low = ((0, 1, 3), (0, 2, 4))
    yield Case("low_index", "payload[{payload[0],1'b1} +: 2]", 5, low)
    yield Case("low_mux", "payload[0] ? payload[4:3] : payload[2:1]", 5, low)
    mux = "payload[0] ? payload[2] : payload[1]"
    yield Case("split", "{payload[2], " + mux + "}", 3, ((0, 1, 2), 2))
    yield Case("both", "{payload[0], " + mux + "}", 3, ((0, 1, 2), 0))
    yield Case("reverse", "{" + mux + ", payload[0]}", 3, (0, (0, 1, 2)))


def check_pins(case, work):
    script = "read_verilog -sv top.sv; hierarchy -top top; proc; opt; techmap; opt; write_json mapped.json"
    subprocess.run(["yosys", "-qp", script], cwd=work, check=True)
    top = json.loads((work / "mapped.json").read_text())["modules"]["top"]
    nets = {n: v["bits"] for n, v in top["netnames"].items()}

    def drivers(kind, output):
        return {
            p[output][0]: p
            for c in top["cells"].values()
            if c["type"] == kind
            for p in [c["connections"]]
        }

    ff, mux = drivers("$_DFF_P_", "Q"), drivers("$_MUX_", "Y")
    sources = nets["payload"] + nets.get("sel", [])
    for i, bit in enumerate(sources):
        assert ff[bit]["C"] == nets["src_clk"] and ff[bit]["D"] == [nets["din"][i]]
    for j, pin in enumerate(case.pins):
        flop = ff[nets["q"][j]]
        assert flop["C"] == nets["dst_clk"]
        (d,) = flop["D"]
        if isinstance(pin, int):
            assert d == sources[pin]
        else:
            assert [mux[d][p][0] for p in "SAB"] == [sources[i] for i in pin]


def check_capture(case, work):
    count = 1 << case.width
    (work / "tb.sv").write_text(f"""module tb;
    logic src_clk = 0, dst_clk = 0;
    logic [{case.width - 1}:0] din;
    wire [1:0] q;
    top dut(.*);
    initial for (integer i = 0; i < {count}; i++) begin
        din = i;
        #1 src_clk = 1; #1 src_clk = 0; #1 dst_clk = 1; #1 dst_clk = 0;
        $display("%b", q);
    end
endmodule
""")
    subprocess.run(
        ["iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv", "tb.sv"],
        cwd=work,
        check=True,
    )
    samples = subprocess.check_output(["vvp", "sim"], cwd=work, text=True).splitlines()
    assert len(samples) == count
    for i, sample in enumerate(samples):
        for j, pin in enumerate(case.pins):
            k = pin if isinstance(pin, int) else pin[1 + ((i >> pin[0]) & 1)]
            assert int(sample[1 - j]) == (i >> k) & 1, (case.name, i, j, sample)
    return count


if __name__ == "__main__":
    with TemporaryDirectory() as folder:
        for case in cases():
            path = Path(folder)
            (path / "top.sv").write_text(case.rtl())
            check_pins(case, path)
            print(
                case.name,
                len(case.roles()),
                "roles,",
                check_capture(case, path),
                "captures",
            )
