"""Replay packed counter indices and check the register pins without a CDC tool."""

import argparse
import csv
import json
import subprocess
from dataclasses import dataclass
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
VECTORS = tuple(map("".join, product("01xz", repeat=3)))
BINARY = tuple(map("".join, product("01", repeat=3)))
SOURCES = "ptu"


@dataclass(frozen=True)
class Sample:
    name: str
    selected: str
    local: bool = False

    @property
    def rtl(self):
        return (HERE / "rtl" / (self.name + ".sv")).read_text()

    @property
    def roles(self):
        return {s: "data" if s == self.selected else "absent" for s in SOURCES}

    def expected(self, bits):
        return bits[SOURCES.index(self.selected)]


def cases():
    # The last counter value is 3'b100. The smallest index names the
    # leftmost bit of an ascending range and the rightmost bit otherwise.
    yield Sample("asc_bit_sel", "p")
    yield Sample("des_bit_sel", "u")
    yield Sample("asc_bit_sel_lo", "p")
    yield Sample("des_bit_sel_lo", "u")


def check_csv():
    expected = [["case", "source", "dest", "launch_clock", "capture_clock", "role", "alert"]]
    for case in cases():
        for source, role in case.roles.items():
            alert = "raw" if role == "data" else "absent"
            expected.append([case.name, source, "q", "src_clk", "dst_clk", role, alert])
    with (HERE / "labels.csv").open(newline="") as stream:
        if list(csv.reader(stream)) != expected:
            raise ValueError("labels.csv disagrees with the final counter bits")


def run(cwd, *command):
    proc = subprocess.run(command, check=False, cwd=cwd, capture_output=True, text=True, timeout=60)
    if proc.returncode:
        raise ValueError(f"{cwd.name}: {command} failed\n{proc.stdout[-400:]}\n{proc.stderr[-400:]}")
    return proc.stdout


def testbench(vectors):
    lines = [
        "module tb; logic a,b,x,y,z; wire q,u;",
        "top dut(a,b,x,y,z,q,u);",
        "initial begin a=0; b=0;",
    ]
    for bits in vectors:
        lines.append(
            f"  {{x,y,z}}=3'b{bits}; #1 a=1; #1 a=0; #1 b=1; #1 b=0;"
            ' $display("row %b %b %b", {x,y,z}, q, u);'
        )
    return "\n".join(lines + ["  $finish;", "end", "endmodule", ""])


def replay(cwd, stage):
    if stage == "verilator":
        run(
            cwd,
            "verilator",
            "--binary",
            "--timing",
            "-j",
            "2",
            "-Wno-fatal",
            "--top-module",
            "tb",
            "top.sv",
            "binary.sv",
        )
        log = run(cwd, "./obj_dir/Vtb")
    else:
        tb = "tb.sv" if stage == "top" else "binary.sv"
        run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", stage + ".sv", tb)
        log = run(cwd, "vvp", "sim")
        (cwd / "sim").unlink()
    (cwd / (stage + ".txt")).write_text(log)
    rows = {}
    for line in log.splitlines():
        if line.startswith("row "):
            _, bits, q, u = line.split()
            if bits in rows or bits[2] != u:
                raise ValueError(f"{cwd.name}: {stage}: invalid stimulus {line}")
            rows[bits] = q
    if tuple(rows) != (VECTORS if stage == "top" else BINARY):
        raise ValueError(f"{cwd.name}: {stage}: incomplete replay")
    return rows


def check_pins(cwd, case):
    top = json.loads((cwd / "slang.json").read_text())["modules"]["top"]
    wires = {k: v["bits"] for k, v in top["netnames"].items()}
    for signal in SOURCES + "q":
        cells = [
            cell
            for cell in top["cells"].values()
            if cell["type"] == "$dff" and cell["connections"]["Q"] == wires[signal]
        ]
        if len(cells) != 1 or cells[0]["parameters"]["CLK_POLARITY"][-1] != "1":
            raise ValueError(f"{case.name}: expected a rising-edge FF for {signal}")
        pins = cells[0]["connections"]
        clk, data = ("dst_clk", case.selected) if signal == "q" else ("src_clk", signal + "_i")
        if pins["CLK"] != wires[clk] or pins["D"] != wires[data]:
            raise ValueError(f"{case.name}: wrong {signal} clock or D pin {pins}")


def synthesize(cwd, case, stage):
    slang = stage == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    lines = [
        read + " top.sv",
        "hierarchy -top top",
        "proc",
        "check -assert",
        f"write_verilog -noattr {stage}.sv",
    ]
    if slang:
        lines.append("write_json slang.json")
        for bits in BINARY:
            init = " ".join(f"-set-init {s} {v}" for s, v in zip(SOURCES, bits))
            lines.append(f"sat -seq 2 {init} -prove-skip 1 -prove q {case.expected(bits)} -verify")
    (cwd / (stage + ".ys")).write_text("\n".join(lines) + "\n")
    plugin = ["-m", "slang"] if slang else []
    log = run(cwd, "yosys", "-Q", "-T", *plugin, stage + ".ys")
    (cwd / (stage + ".log")).write_text(log)
    if slang:
        if log.count("SAT proof finished - no model found: SUCCESS!") != len(BINARY):
            raise ValueError(f"{case.name}: incomplete SAT proofs")
        check_pins(cwd, case)


def observe_native(cwd, case):
    # The native frontend is a comparison, never an input to the labels.
    try:
        synthesize(cwd, case, "native")
        rows = replay(cwd, "native")
    except (ValueError, OSError, subprocess.TimeoutExpired) as error:
        return {"error": str(error)}
    matches = [s for i, s in enumerate(SOURCES) if all(q == bits[i] for bits, q in rows.items())]
    differences = {bits: q for bits, q in rows.items() if q != case.expected(bits)}
    return {"matches": matches, "different_outputs": differences}


def verify(out, native, verilator):
    check_csv()
    counts = {"circuits": 0, "labels": 0, "sat": 0}
    observations = {}
    for case in cases():
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        (cwd / "tb.sv").write_text(testbench(VECTORS))
        (cwd / "binary.sv").write_text(testbench(BINARY))
        synthesize(cwd, case, "slang")
        for stage in ["top", "slang", "verilator"] if verilator else ["top", "slang"]:
            rows = replay(cwd, stage)
            for bits, q in rows.items():
                if q != case.expected(bits):
                    raise ValueError(
                        f"{case.name}: {stage} {bits} got {q}, expected {case.expected(bits)}"
                    )
            counts[stage] = counts.get(stage, 0) + len(rows)
        counts["circuits"] += 1
        counts["labels"] += len(case.roles)
        counts["sat"] += len(BINARY)
        if native:
            observations[case.name] = observe_native(cwd, case)
    report: dict[str, object] = {"checked": counts}
    if native:
        report["native"] = {"version": run(out, "yosys", "-V").strip(), "cases": observations}
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep stimuli, scripts, netlists and logs")
    parser.add_argument("--native", action="store_true", help="Observe Yosys read_verilog separately")
    parser.add_argument("--verilator", action="store_true", help="Also check binary RTL in Verilator")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        result = verify(args.save or Path(tmp), args.native, args.verilator)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
