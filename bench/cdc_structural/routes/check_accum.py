"""Check register support and combinational cycles in a Yosys gate netlist."""
import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def derive(name, cycles):
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "gates.json"
        script = (f"read_verilog -sv {name}.sv; hierarchy -top top; proc; opt; techmap; opt; "
                  f'scc -expect {cycles}; write_json "{out}"')
        subprocess.run(["yosys", "-q", "-p", script], cwd=HERE, check=True)
        top = json.loads(out.read_text())["modules"]["top"]
    drivers, flops = {}, {}
    for gate in top["cells"].values():
        pins = gate["connections"]
        if gate["type"] == "$_DFF_P_":
            flops[pins["Q"][0]] = pins["D"][0]
            continue
        if set(pins) - {"Y", "A", "B", "S"} or any(len(v) != 1 for v in pins.values()):
            raise ValueError(f"Unexpected cell {gate['type']}")
        drivers[pins["Y"][0]] = [v[0] for k, v in pins.items() if k != "Y"]
    refs = {bit: f"{reg}[{lane}]" for reg, net in top["netnames"].items() if reg.endswith("_q")
            for lane, bit in enumerate(net["bits"])}

    def support_of(bit):
        active, seen, support = set(), set(), set()

        def walk(net):
            if net in active:
                return True
            if net in flops:
                support.add(refs[net])
                return False
            if net in seen or net in ("0", "1"):
                return False
            active.add(net)
            cyclic = False
            for dep in drivers[net]:
                cyclic |= walk(dep)
            active.remove(net)
            seen.add(net)
            return cyclic

        return walk(flops[bit]), sorted(support)

    for dest, port in sorted(top["ports"].items()):
        if port["direction"] != "output":
            continue
        for lane, bit in enumerate(port["bits"]):
            loop, support = support_of(bit)
            yield [name, dest, str(lane), str(int(loop)), " ".join(support)]


def labels():
    return [*derive("accum", 0), *derive("loops", 5), *derive("order", 0), *derive("masked", 1)]


if __name__ == "__main__":
    with (HERE / "accum.csv").open() as f:
        expected = list(csv.reader(f))[1:]
    actual = labels()
    if actual != expected:
        raise ValueError(f"Unexpected support: {actual}")
    print(f"Verified {len(actual)} destination bits and six combinational cycles.")
