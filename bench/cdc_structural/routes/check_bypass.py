"""Check the labels against Yosys netlist pins, independently of svlens."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def check():
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp, "net.json")
        script = ('read_verilog -sv bypass.sv; hierarchy -top top; proc; flatten; '
                  f'opt_expr; opt_clean; write_json "{out}"')
        subprocess.run(["yosys", "-q", "-p", script], cwd=HERE, check=True, timeout=30)
        net = json.loads(out.read_text())["modules"]["top"]
    pins = {name: sig["bits"][0] for name, sig in net["netnames"].items() if len(sig["bits"]) == 1}
    drivers = {}
    for cell in net["cells"].values():
        if cell["type"] == "$scopeinfo":
            continue
        kind, ports = cell["type"], cell["connections"]
        assert kind in ("$dff", "$mux", "$shiftx", "$not"), kind
        out_bit, = ports["Q" if kind == "$dff" else "Y"]
        assert out_bit not in drivers
        drivers[out_bit] = kind, ports

    def d_input(name, clock):
        kind, ports = drivers[pins[name]]
        assert kind == "$dff" and ports["CLK"] == [pins[clock]]
        bit, = ports["D"]
        return bit

    def classify(source, first):
        if source == first:
            return "copy"
        kind, ports = drivers[first]
        if kind == "$dff":
            return "absent"
        selector = {"$mux": "S", "$shiftx": "B"}[kind]
        if source in ports[selector]:
            return "control"
        for pin in ("A", "B") if kind == "$mux" else ("A",):
            for bit in ports[pin]:
                if bit == source or (drivers[bit][0] == "$not" and drivers[bit][1]["A"] == [source]):
                    return "logic"
        return "absent"

    with (HERE / "bypass.csv").open() as file:
        rows = list(csv.DictReader(file))
    assert len({(r["launch"], r["first"]) for r in rows}) == len(rows) == 8
    for row in rows:
        d_input(row["launch"], "src_clk")
        assert d_input(row["second"], "dst_clk") == pins[row["first"]]
        role = classify(pins[row["launch"]], d_input(row["first"], "dst_clk"))
        assert role == row["role"], (row, role)
    print(f"Verified {len(rows)} launch/first pairs and their second captures.")


if __name__ == "__main__":
    check()
