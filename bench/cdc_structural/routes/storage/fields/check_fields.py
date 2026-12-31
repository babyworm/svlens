"""Check the identity of the two source Q pins and possible settled receiver values."""

import json
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

if __package__:
    from .field_cases import cases
else:
    from field_cases import cases


def inspect(name, net):
    wires = {key: value["bits"] for key, value in net["netnames"].items()}
    flops = {cell["connections"]["Q"][0]: cell["connections"]
             for cell in net["cells"].values() if cell["type"] == "$_DFF_P_"}

    def sampled(q, clock):
        if q not in flops or flops[q]["C"] != wires[clock]:
            raise ValueError(f"{name} has an unexpected FF or clock on net {q}")
        return flops[q]["D"][0]

    if "mem" in wires:
        storage = wires["mem"]
    else:
        # memory_map names words by their declared indices, even for [0:1].
        order = (1, 0) if name.startswith("unpacked_up_") else (0, 1)
        storage = [bit for i in order for bit in wires[f"mem[{i}]"]]
    if len(storage) != 8 or len(set(storage)) != 8:
        raise ValueError(f"{name} needs eight distinct storage Q pins")
    written = {j for j, q in enumerate(storage) if sampled(q, "a") != q}
    _, shape, pair = name.rsplit("_", 2)
    if written != {"partial": {1, 2, 5, 6}, "full": set(range(8)), "scalar": {1, 5}}[shape]:
        raise ValueError(f"{name} has unexpected storage writes at {sorted(written)}")

    if len({wires[stage][0] for stage in ("ff0", "ff1", "q0", "q1")}) != 4:
        raise ValueError(f"{name} has a shared receiver stage")
    origins = []
    for i in range(2):
        first, second = wires[f"ff{i}"][0], wires[f"q{i}"][0]
        if sampled(second, "b") != first:
            raise ValueError(f"{name} bypasses receiver stage {i}")
        origins.append(storage.index(sampled(first, "b")))
    if origins != [1, {"same": 1, "rows": 5, "lanes": 2}[pair]]:
        raise ValueError(f"{name} has unexpected storage origins {origins}")
    return origins[0] == origins[1]


def check(name, rtl, duplicate):
    # Load the two write commands on steps 2 and 3. The last write has
    # reached storage on step 5 and both receiver stages on step 7.
    script = [
        "read_slang --top top top.sv", "proc", "memory_map", "techmap", "opt_expr",
        "check -assert", "write_json pins.json", "async2sync", "opt_clean",
    ]
    outputs = {"00", "01", "10", "11"}
    for bits in sorted(outputs):
        script.append(
            "sat -seq 7 -set rst_n 1 -set-at 1 rst_n 0 -set e 0 -set-at 2 e 1 -set-at 3 e 1 "
            "-set-at 2 i 0 -set-at 3 i 1 "
            f"-set-at 7 q0 {bits[0]} -set-at 7 q1 {bits[1]} -show q0 -show q1 -dump_json pair{bits}.json"
        )
    with tempfile.TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        (tmp / "top.sv").write_text(rtl)
        (tmp / "check.ys").write_text("\n".join(script) + "\n")
        subprocess.run(["yosys", "-q", "-m", "slang", "-s", "check.ys"], cwd=tmp, timeout=30, check=True)
        net = json.loads((tmp / "pins.json").read_bytes())["modules"]["top"]
        if inspect(name, net) != duplicate:
            raise ValueError(f"{name} has an incorrect storage identity label")
        # Yosys emits a witness file only if the requested pair is satisfiable.
        found = {bits for bits in outputs if (tmp / f"pair{bits}.json").is_file()}
        if found != ({"00", "11"} if duplicate else outputs):
            raise ValueError(f"{name} has unexpected binary outcomes {sorted(found)}")
    return found


if __name__ == "__main__":
    seen = set()
    totals = Counter()
    for name, rtl, duplicate in cases():
        if name in seen:
            raise ValueError(f"Repeated case {name}")
        seen.add(name)
        outcomes = check(name, rtl, duplicate)
        totals["duplicate" if duplicate else "distinct"] += 1
        totals["satisfiable"] += len(outcomes)
        totals["unsatisfiable"] += 4 - len(outcomes)
    print(f"Verified {len(seen)} storage designs. {dict(totals)}")
