"""Measure which floating lanes propagate and which data bits affect each receiver."""
import json
import subprocess
import tempfile
from pathlib import Path


def simulate(root, names, probes):
    pins = [f"{instance}.{name}" for name in names for instance in ("floating", "fixed")]
    observe = f'$display("{" ".join(["%b"] * len(pins))}", {", ".join(pins)});'
    force = "\n".join(f"force floating.{pin} = 1'b0; #1; {observe} release floating.{pin};" for pin in probes)
    tb = f"""
module tb;
    reg [3:0] d, side;
    masked_inputs floating(.d(d), .side(side));
    masked_inputs #(.Repair(1)) fixed(.d(d), .side(side));
    integer n;
    initial begin
        for (n = 0; n < 256; n = n + 1) begin
            {{side, d}} = n;
            #1;
            {observe}
        end
        {force}
    end
endmodule
"""
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "tb.sv").write_text(tb)
        subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "test", root / "masked.sv", "tb.sv"],
                       cwd=tmp, check=True, timeout=30)
        result = subprocess.run(["vvp", "test"], cwd=tmp, capture_output=True, text=True, check=True, timeout=30)
    rows = [row.split() for row in result.stdout.splitlines()]
    assert len(rows) == 256 + len(probes) and all(len(row) == len(pins) for row in rows)
    return rows[:256], rows[256:]


def verify():
    root = Path(__file__).resolve().parent
    labels = json.loads((root / "labels.json").read_text())
    probes = [f"bus[{i}]" for i in range(4, 8)] + [f"reverse_bus[{i}]" for i in range(4)]
    rows, forced = simulate(root, labels, probes)
    for i, (name, case) in enumerate(labels.items()):
        # Repair one wire bit at a time, independent of the analyzer's
        # choice to suppress exact origins through logic.
        sources = [pin for j in case["gaps"] for pin, row in zip(probes, forced, strict=True)
                   if row[2*i][7-j] in "01"]
        assert sources == case["floating"], (name, sources)
        dependencies = [set() for _ in range(8)]
        for n, row in enumerate(rows):
            raw, repaired = row[2*i:2*i+2]
            # A literal X or Z can survive repair. Attribute only changes
            # caused by driving the missing lanes.
            gaps = [j for j, (before, after) in enumerate(zip(raw[::-1], repaired[::-1], strict=True))
                    if before in "xz" and after in "01"]
            assert gaps == case["gaps"], (name, n, gaps)
            for bit in range(4):
                flipped = rows[n ^ (1 << bit)][2*i]
                for j, (a, b) in enumerate(zip(raw, flipped, strict=True)):
                    if a != b:
                        dependencies[j].add(str(bit))
        lanes = "".join("".join(bits) if bits else "-" for bits in dependencies)
        assert lanes == case["tx_msb_first"], (name, lanes)
    print(f"{len(labels)} receiver labels matched all {len(rows)} input patterns before and after repair")


if __name__ == "__main__":
    verify()
