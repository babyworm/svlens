"""Validate the lane labels independently with Yosys. Run from any directory."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def verify(binary):
    root = Path(__file__).resolve().parent
    labels = json.loads((root / "labels.json").read_text())
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "flat.json"
        script = f'read_verilog -sv packed.sv; hierarchy -top packed_casts; proc; flatten; opt; write_json "{out}"'
        subprocess.run([binary, "-q", "-p", script], cwd=root, check=True, timeout=30)
        ports = json.loads(out.read_text())["modules"]["packed_casts"]["ports"]
    source = ports.pop("d")["bits"]
    assert labels.keys() == ports.keys()
    for name, case in labels.items():
        # Flat wire IDs expose permutations, replication and dropped inputs.
        lanes = "".join("-" if b == "0" else str(source.index(b)) for b in reversed(ports[name]["bits"]))
        assert lanes == case["lanes_msb_first"], (name, lanes)
        missing = [i for i in range(len(source)) if str(i) not in lanes]
        if case.get("selected"):
            # The designer explicitly selected a field. This is a rule policy.
            assert missing and case["lost"] is None, (name, missing)
        else:
            span = case["lost"]
            assert missing == (list(range(span[0], span[1] + 1)) if span else []), (name, missing)
    print(f"{len(labels)} width cases matched flattened RTL")


if __name__ == "__main__":
    verify(sys.argv[1] if len(sys.argv) > 1 else "yosys")
