"""Optional exact bit influence check on the Yosys AND/inverter network."""

import json
import subprocess
from functools import cache


def verify_bits(path, z3, sizes, expected):
    module = json.loads(path.read_text())["modules"]["writer"]
    pins = {k: v["bits"] for k, v in module["ports"].items()}
    drivers = {c["connections"]["Y"][0]: c for c in module["cells"].values()}
    index = {b: i for i, b in enumerate(pins["src"])}
    if len(index) != sum(sizes.values()):
        raise ValueError("Lost a Q bit in the write cut")
    commands = ["(set-logic QF_FD)", "(set-option :timeout 5000)"]

    def define(name, expr):
        commands.extend([f"(declare-const {name} Bool)", f"(assert (= {name} {expr}))"])

    for b, i in index.items():
        commands.extend([f"(declare-const d{i} Bool)", f"(declare-const a{b} Bool)"])
        define(f"b{b}", f"(xor a{b} d{i})")
    # A check assumes exactly one toggle by selecting one member of this set.
    commands.append("(assert ((_ at-most 1) " + " ".join(f"d{i}" for i in index.values()) + "))")

    def symbol(bit, copy):
        return f"{copy}{bit}" if type(bit) is int else {"0": "false", "1": "true"}[bit]

    @cache
    def emit(bit):
        if type(bit) is not int:
            return 0
        if bit in index:
            return 1 << index[bit]
        cell = drivers[bit]
        operator = {"$_AND_": "and", "$_NOT_": "not"}[cell["type"]]
        inputs = [cell["connections"][k][0] for k in ("A", "B") if k in cell["connections"]]
        support = 0
        for x in inputs:
            support |= emit(x)
        for copy in "ab":
            args = " ".join(symbol(x, copy) for x in inputs)
            define(symbol(bit, copy), f"({operator} {args})")
        return support

    enable, = pins["en"]
    emit(enable)
    define("both", f"(and {symbol(enable, 'a')} {symbol(enable, 'b')})")
    outputs = []
    for role in ("en", "addr", "data"):
        for lane, bit in enumerate(pins[role]):
            support = emit(bit)
            expr = f"(xor {symbol(bit, 'a')} {symbol(bit, 'b')})"
            name = role + str(lane)
            define(name, expr if role == "en" else f"(and both {expr})")
            outputs.append((name, support, role, lane))
    tests = []
    offsets = [(name, i) for name, size in sizes.items() for i in range(size)]
    for toggle, (key, i) in enumerate(offsets):
        pin = expected[key].pins[i] if key != "primary" else None
        for name, support, role, lane in outputs:
            mask = {"en": pin.enable, "addr": pin.address, "data": pin.data | pin.select}[role] if pin else 0
            want = bool(mask & (1 << lane))
            if not support & (1 << toggle):
                if want:
                    raise ValueError(f"No path from {key}[{i}] to {name}")
                continue
            commands.append(f"(check-sat-assuming (d{toggle} {name}))")
            tests.append((key, i, name, "sat" if want else "unsat"))
    result = subprocess.run([z3, "-in", "-smt2"], input="\n".join(commands) + "\n", text=True,
                            capture_output=True, timeout=300, check=True)
    for (key, i, name, want), got in zip(tests, result.stdout.splitlines(), strict=True):
        if got != want:
            raise ValueError(f"{key}[{i}] to {name} expected {want}, got {got}")
