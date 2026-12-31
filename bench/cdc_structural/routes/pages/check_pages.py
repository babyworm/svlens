"""Check dynamic array labels by evaluating the mapped Yosys mux network."""

import csv
import itertools
import json
import subprocess
import tempfile
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = ("bank_q", "kind_q", "page_q", "sel_q", "a_q", "b_q", "c_q", "d_q")
STATES = range(1 << (len(SOURCES) + 1))


def cases():
    template = (HERE / "pages.sv").read_text()
    labels = defaultdict(dict)
    names = {}
    with (HERE / "labels.csv").open() as stream:
        for row in csv.DictReader(stream):
            number, name = int(row["case"]), row["name"]
            source, role = row["source"], row["role"]
            if names.setdefault(number, name) != name or source in labels[number]:
                raise ValueError(f"Inconsistent case or duplicate label: {row}")
            if role not in ("absent", "data", "control") or row["active"] != str(int(role != "absent")):
                raise ValueError(f"Inconsistent activity and role: {row}")
            labels[number][source] = role
    if set(labels) != set(range(8)) or len(set(names.values())) != 8 or template.count("CASE = 0") != 1:
        raise ValueError("Expected eight distinct mux examples")
    for number, name in sorted(names.items()):
        if set(labels[number]) != set(SOURCES):
            raise ValueError(f"Wrong source list for {name}")
        yield name, template.replace("CASE = 0", f"CASE = {number}"), labels[number]


def classify(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Lower indexed reads to one-bit muxes. Keep even unused launch FFs.
        script = "read_slang --top top top.sv; proc; techmap; opt_expr; check -assert; write_json pins.json"
        subprocess.run(["yosys", "-m", "slang", "-q", "-p", script], cwd=tmp, timeout=30, check=True)
        net = json.loads(Path(tmp, "pins.json").read_bytes())["modules"]["top"]
    pins = {}
    for cell in net["cells"].values():
        kind = cell["type"]
        if kind not in ("$_DFF_P_", "$_MUX_", "$_NOT_"):
            raise ValueError(f"Unsupported gate {kind}")
        ports = {}
        for port, bits in cell["connections"].items():
            (ports[port],) = bits
        output = ports["Q" if kind == "$_DFF_P_" else "Y"]
        pins[output] = kind, ports

    def wire(name):
        (bit,) = net["netnames"][name]["bits"]
        return bit

    columns = {}
    roles = {name: set() for name in SOURCES}
    for i, name in enumerate((*SOURCES, "first_q")):
        q = wire(name)
        kind, ports = pins[q]
        if kind != "$_DFF_P_" or q in columns:
            raise ValueError(f"Missing or aliased FF {name}")
        clock = "dst_clk" if name == "first_q" else "src_clk"
        if ports["C"] != wire(clock) or (name in SOURCES and ports["D"] != wire(name[:-1] + "i")):
            raise ValueError(f"Unexpected FF connections for {name}")
        columns[q] = name, [(state >> i) & 1 for state in STATES]

    def table(bit, role):
        if bit in ("0", "1"):
            return [int(bit)] * len(STATES)
        if bit in columns:
            name, values = columns[bit]
            if name != "first_q":
                roles[name].add(role)
            return values
        kind, ports = pins[bit]
        low = table(ports["A"], role)
        if kind == "$_NOT_":
            return [1 - x for x in low]
        high = table(ports["B"], role)
        # A selected field that drives the capture enable is also control.
        select = table(ports["S"], "control")
        return [high[i] if select[i] else low[i] for i in STATES]

    result = {}
    capture = table(pins[wire("first_q")][1]["D"], "data")
    for i, name in enumerate(SOURCES):
        active = any(capture[s] != capture[s ^ (1 << i)] for s in STATES)
        if active != bool(roles[name]) or len(roles[name]) > 1:
            raise ValueError(f"Ambiguous role or insensitive path from {name}")
        result[name] = next(iter(roles[name]), "absent")
    return result


def writes():
    template = (HERE / "writes.sv").read_text()
    for field, bank, page in itertools.product(range(3), range(2), range(2)):
        params = f"FIELD = {field}, BANK = {bank}, PAGE = {page}"
        rtl = template.replace("FIELD = 0, BANK = 1, PAGE = 1", params)
        labels = {"bank_q": "control", "page_q": "control", "data_q": "data"}
        yield (field, bank, page), rtl, labels if field == 0 else dict.fromkeys(labels, "absent")


def check_writes():
    # Fix the three launch bits, let the FFs advance once and check the
    # actual receiving Q independently of any split into data/control.
    for (field, bank, page), rtl, _ in writes():
        commands = ["read_slang --top top top.sv", "proc", "check -assert"]
        for i, j, data in itertools.product(range(2), repeat=3):
            expected = int(field == 0 and i == bank and j == page and data)
            commands.append(f"sat -seq 2 -set-init bank_q {i} -set-init page_q {j} -set-init data_q {data} "
                            f"-prove first_q {expected} -prove-skip 1 -verify")
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            subprocess.run(["yosys", "-m", "slang", "-q", "-p", "; ".join(commands)],
                           cwd=tmp, timeout=30, check=True)


if __name__ == "__main__":
    counts = Counter()
    for name, rtl, expected in cases():
        actual = classify(rtl)
        if actual != expected:
            raise ValueError(f"{name}: expected {expected}, got {actual}")
        counts.update(actual.values())
    print(f"Verified {sum(counts.values())} pairs over {len(STATES)} states per case: {dict(counts)}")
    check_writes()
    print("Verified 12 indexed writes over 8 launch states each")
