"""Cross-check chained width loss against flattened Yosys wiring."""
import json
import subprocess
import sys
import tempfile
from collections import Counter
from itertools import product
from pathlib import Path


def design(middle, signed, ascending):
    def span(hi, lo):
        return f"[{7-hi}:{7-lo}]" if ascending else f"[{hi}:{lo}]"

    cases = {}
    for low in range(1, middle):
        short = f"{8-low}'b0"
        pad = f"{8-middle}'b0"
        n = f"wire {signed} [{middle-1}:0] m=a; wire {signed} [{low-1}:0] l=m;"
        cast = n.replace("m=a", f"m={middle}'(a)").replace("l=m", f"l={low}'(m)")
        high = f"a{span(7, low)}"
        recovered = f"a{span(middle-1, low)}"
        # The expected surviving width must be a real conversion site.
        # Explicit selections and internal holes have no such label.
        variants = {
            "twice": (low, n, f"{{{short},l}}"),
            "casts": (low, cast, f"{{l,{short}}}"),
            "port_cast": (low, n, f"{{{short},{low}'(m)}}"),
            "restore": (middle, n, f"{{{pad},{recovered},l}}"),
            "move": (middle, cast, f"{{{recovered},{pad},l}}"),
            "rejoin": (middle, n, f"{{{pad},m[{middle-1}:{low}],l}}"),
            "full": (None, n, f"{{{high},l}}"),
            "swap": (None, cast, f"{{l,{high}}}"),
            "gap": (None, cast, f"{{a{span(7,middle)},{middle-low}'b0,l}}"),
            "field": (None, n, f"{{{short},m[{low-1}:0]}}"),
            "selected_first": (None, n.replace("m=a", f"m=a{span(middle-1,0)}"), f"{{{short},l}}"),
            "selected_last": (None, n.replace("l=m", f"l=m[{low-1}:0]"), f"{{{short},l}}"),
        }
        if low >= 2:
            variants["partial"] = (None, n, f"{{{9-low}'b0,l[{low-2}:0]}}")
            variants["third"] = (low-1, n + f" wire [{low-2}:0] k=l;", f"{{{9-low}'b0,k}}")
        if middle-low >= 2:
            variants["hole"] = (None, n, f"{{{pad},a{span(middle-1,low+1)},1'b0,l}}")
        cases.update({f"{name}_{low}": row for name, row in variants.items()})

    rtl = [f"""module producer(input wire [7:0] d, output wire {signed} [7:0] q); assign q=d; endmodule
module consumer(input wire {signed} [7:0] i, output wire [7:0] q); assign q=i; endmodule
module top(input wire [7:0] d, output wire [7:0] {','.join(cases)});
    wire {signed} {span(7, 0)} a;
    producer tx(d,a);"""]
    for name, (_, declarations, expr) in cases.items():
        rtl.append(f"    if (1) begin: g_{name} {declarations} consumer u({expr},{name}); end")
    return "\n".join([*rtl, "endmodule", ""]), cases


def check(root, yosys, binary, cases, totals):
    script = "read_verilog -sv chain.sv; hierarchy -top top; proc; flatten; opt; write_json flat.json"
    subprocess.run([yosys, "-q", "-p", script], cwd=root, check=True, timeout=30)
    ports = json.loads((root / "flat.json").read_text())["modules"]["top"]["ports"]
    source = ports.pop("d")["bits"]
    assert ports.keys() == cases.keys()
    cmd = [binary, "conn", "chain.sv", "--top", "top", "--format", "json", "-o", "out"]
    result = subprocess.run(cmd, cwd=root, check=False, capture_output=True, text=True, timeout=30)
    assert 0 <= result.returncode < 255, result.stderr
    doc = json.loads((root / "out/connect_report.json").read_text())
    issues = {row["dest"]["instance"]: row for row in doc["issues"]}
    assert result.returncode == len(issues) == len(doc["issues"])
    for name, (width, _, _) in cases.items():
        wired = {source.index(b) for b in ports[name]["bits"] if b != "0"}
        if width:
            assert wired == set(range(width)), (name, wired, width)
        instance = f"top.g_{name}.u"
        row = issues.pop(instance, None)
        if row:
            assert row["type"] == "WIDTH_MISMATCH" and row["severity"] == "ERROR", row
        if width and row:
            assert f"bits [7:{width}] lost" in row["detail"], (name, row)
        totals["TP" if width and row else "FN" if width else "FP" if row else "TN"] += 1
    assert not issues, issues


def sweep(binary, yosys):
    totals = Counter()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for args in product(range(2, 8), ("", "signed"), (False, True)):
            rtl, cases = design(*args)
            (root / "chain.sv").write_text(rtl)
            check(root, yosys, binary, cases, totals)
    print(f"{totals.total()} cases, {totals['TP']} detected, {totals['FN']} missed, "
          f"{totals['TN']} controls, {totals['FP']} false alarms")
    assert totals == {"TP": 564, "TN": 624}, totals


if __name__ == "__main__":
    sweep(Path(sys.argv[1]).resolve(), sys.argv[2] if len(sys.argv) > 2 else "yosys")
